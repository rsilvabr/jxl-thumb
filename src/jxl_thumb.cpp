// jxl-thumb — fast Windows Explorer thumbnails for JPEG XL.
//
// An IThumbnailProvider that decodes only what a thumbnail needs: in a lossy
// (VarDCT) JPEG XL the 1:8 "DC" image is stored before the detail, so for a
// 256 px thumbnail the decoder stops after the first few percent of the file.
// Lossless/modular files, small images and large requests fall back to a full
// decode. Pixels are converted to sRGB and box-filtered down to the requested
// size while they stream out of libjxl, so the full-resolution image is never
// held in memory. A file that carries jxl-photo's thumbnail box (checked by a
// codestream fingerprint) is shown from that small JPEG instead.
//
// Registration is per user (HKCU\Software\Classes): no admin rights, and
// unregistering restores whatever handler Windows had before.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <propsys.h>
#include <thumbcache.h>

#include <wincodec.h>

#include <malloc.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include <jxl/cms.h>
#include <jxl/decode.h>
#include <jxl/thread_parallel_runner.h>

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

// The first read takes this fraction of the file (1/10), within the bounds
// below. The DC of a d=0.05 master ends 5-10 % in, so one read usually holds
// all of it, and libjxl then decodes its groups in parallel; fed in small
// steps it decodes them one by one (84 ms instead of 25 ms on a 45 MP master).
static const ULONG READ_FIRST_DIVISOR = 10;
static const ULONG READ_FIRST_MIN = 1024 * 1024;
static const ULONG READ_FIRST_MAX = 16 * 1024 * 1024;
// Each further read doubles, up to this. A full decode reads this much at a
// time (a 73 MB lossless file: 438 ms in 64 KB steps, 84 ms at once).
static const ULONG READ_CHUNK_MAX = 64 * 1024 * 1024;

// Upper bound on decoder threads per thumbnail. Explorer asks for one
// thumbnail at a time, so a file can have the cores; past 16 threads the
// decode gets no faster (measured on a 32-thread CPU).
static const size_t MAX_THREADS = 16;

// When the 1:8 DC is rendered, libjxl upsamples it to full size; summing every
// 2nd row and column of that takes a third off the render step and stays
// within ~0.6 dB of summing all of it. Full decodes always use every pixel.
static const size_t DC_SAMPLE_STEP = 2;

// Use the 1:8 DC image when its long side is at least this many times the
// requested size (1.0 = the DC is used whenever it has enough pixels).
static const double DC_MIN_RATIO = 1.0;

// What one thumbnail may cost, whatever the file declares: the header is free to
// write. The numbers were measured on 31 December 2026 and 1 January 2027 with
// libjxl 0.13.0, on real and made pictures; bytes a pixel are the most the
// decoder held at once, for a thumbnail of 256 px.
//
// Memory: the least of three.
// 1. What the pixels can need: masters take 1 to 2 bytes a pixel, lossless
//    pictures up to 31, lossy ones with alpha up to 42, four full layers 59 to
//    91, nine channels up to 100; 192 is about twice the most measured. The first
//    gigabyte is for what does not grow with them: the bytes read, and up to
//    0.3 GB more for a thumbnail of 2560 px.
static const uint64_t MEMORY_BASE = 1ull << 30;
static const uint64_t MEMORY_PER_PIXEL = 192;
// 2. What the bytes of the file speak for. 8 GB hold one lossless picture of 500
//    megapixels with alpha (275 if it is progressive), or four layers of 125.
//    Larger ones come in large files: four layers of 181 megapixels, 10 GB in
//    memory, are 16 MB on disk. That is about 130 bytes past the 8 GB for each
//    byte of the file; allowed are eight times as many.
static const uint64_t MEMORY_SMALL = 8ull << 30;
static const uint64_t MEMORY_PER_FILE_BYTE = 1024;
// 3. What the computer can give: half its memory, but never less than
//    MEMORY_SMALL nor more than this, 1.6 times what the largest need measured
//    takes (those four layers).
static const uint64_t MEMORY_MOST = 16ull << 30;

// Time: the same on every computer, however many processors it has. The clock
// also runs while other programs hold them, so this is wide: a photo of 45
// megapixels takes up to 1.4 s here, a lossless picture of 181 megapixels 2 to
// 3 s, four layers of 45 megapixels 1 to 3 s. Held to one thread on one processor
// the slowest of them under 8 MB took 7.3 s, a third of the time it is given. Many
// layers take more (44 of them 16 to 23 s), and they, too, come in large files: at
// most 1.3 s for each MB, so over 8 MB each MB brings 3 s, up to WAIT_MOST_MS.
// Waiting for the disk does not count.
// The end is not a hard one: tasks that run are waited for.
static const uint64_t WAIT_LEAST_MS = 24 * 1000;
static const uint64_t WAIT_PER_FILE_MB_MS = 3000;
// Windows gives one thumbnail 60 s unless told otherwise (ExtractionTimeoutInMS,
// read in thumbcache.dll 10.0.26100).
static const uint64_t WAIT_MOST_MS = 60 * 1000;

static_assert(MEMORY_SMALL <= MEMORY_MOST && WAIT_LEAST_MS <= WAIT_MOST_MS, "see std::clamp");

// ---------------------------------------------------------------------------

// {EF830030-FBD6-4B62-BFD4-0DBD590D6135}
static const CLSID CLSID_JxlThumb = {
    0xef830030, 0xfbd6, 0x4b62, {0xbf, 0xd4, 0x0d, 0xbd, 0x59, 0x0d, 0x61, 0x35}};
static const wchar_t kClsidStr[] = L"{EF830030-FBD6-4B62-BFD4-0DBD590D6135}";
static const wchar_t kThumbnailHandlerIid[] = L"{e357fccd-a995-4576-b01f-234630154e96}";
static const wchar_t kExtension[] = L".jxl";
static const wchar_t kDescription[] = L"jxl-thumb JPEG XL thumbnail provider";

static HINSTANCE g_module = nullptr;
static std::atomic<long> g_locks{0};

// ---------------------------------------------------------------------------
// The budget of one thumbnail. What libjxl and this file reserve is counted, and
// the clock is looked at wherever libjxl gives control back: at a reservation,
// at each task of a parallel loop, between its events. Past either limit
// libjxl's reservations and tasks are refused, it gives its error, and the file
// gets no thumbnail. A refusal is final: libjxl can go on without some of its
// memory (a color transform), and the picture would be another one.
// ---------------------------------------------------------------------------

static uint64_t Now() {  // in 100 ns; stands still while the computer sleeps
  ULONGLONG t = 0;
  QueryUnbiasedInterruptTime(&t);
  return t;
}

struct Budget {
  std::atomic<int64_t> used{0};
  std::atomic<int64_t> most{static_cast<int64_t>(MEMORY_BASE)};  // until the size is known
  std::atomic<uint64_t> end{~0ull};
  std::atomic<bool> spent{false};

  bool Spent() {
    if (!spent && Now() > end) spent = true;
    return spent;
  }

  bool Take(int64_t n) {
    if (Spent()) return false;
    if (n <= most) {  // a larger one could wrap the sum
      if (used.fetch_add(n) + n <= most) return true;
      used -= n;
    }
    spent = true;
    return false;
  }

  // libjxl's memory manager.
  static void* Alloc(void* opaque, size_t n) {
    auto* self = static_cast<Budget*>(opaque);
    n = std::max<size_t>(n, 1);
    if (n > INT64_MAX || !self->Take(static_cast<int64_t>(n))) return nullptr;
    void* p = malloc(n);
    if (!p) {
      self->used -= n;
      self->spent = true;
    }
    return p;
  }
  static void Free(void* opaque, void* p) {
    if (p) static_cast<Budget*>(opaque)->used -= _msize(p);
    free(p);
  }
};

// The budget of the thumbnail this thread works on; null for all other work.
// What libjxl keeps in std::vector does not pass its memory manager (a file of
// 13 KB made it reserve 7 GB there), so this DLL's new and delete count too. They
// do so in pieces of 64 KB: a decode can make millions of small ones, on 16
// threads. The 64 KB are chosen, not measured: 16 threads can hold back 1 MB.
static thread_local Budget* t_budget = nullptr;
static thread_local int64_t t_owed = 0;  // what this thread has not told it yet
static const int64_t OWED_MOST = 65536;

static void Settle(Budget* budget) {
  budget->used += t_owed;
  t_owed = 0;
}

void* operator new(size_t n) {
  n = std::max<size_t>(n, 1);
  Budget* const b = t_budget;
  if (b) {
    if (n > INT64_MAX / 2) {  // cannot be counted, nor given
      b->spent = true;
      throw std::bad_alloc();
    }
    t_owed += n;
    if (t_owed > OWED_MOST) {
      if (!b->Take(t_owed)) {
        t_owed -= n;
        throw std::bad_alloc();
      }
      t_owed = 0;
    }
  }
  void* p = malloc(n);
  if (!p) {
    if (b) {
      t_owed -= n;
      b->spent = true;
    }
    throw std::bad_alloc();
  }
  return p;
}
void operator delete(void* p, size_t n) noexcept {
  if (Budget* const b = t_budget; b && p) {
    t_owed -= n;
    if (t_owed < -OWED_MOST) Settle(b);
  }
  free(p);
}
void operator delete(void* p) noexcept { operator delete(p, p ? _msize(p) : 0); }

// What this thread reserves counts for `b` while the scope lives.
struct BudgetScope {
  Budget* const before = t_budget;
  const int64_t owed = t_owed;
  explicit BudgetScope(Budget* b) { t_budget = b; t_owed = 0; }
  ~BudgetScope() {
    if (t_budget) Settle(t_budget);
    t_budget = before;
    t_owed = owed;
  }
  BudgetScope(const BudgetScope&) = delete;
  BudgetScope& operator=(const BudgetScope&) = delete;
};

// libjxl's runner: JxlThreadParallelRunner, with a look at the budget before the
// loop and before each task. The tasks already running are waited for. Nothing is
// thrown out of a worker thread, where it would end the process.
struct Runner {
  Budget* budget = nullptr;
  void* pool = nullptr;  // null: one thread
  void* jxl = nullptr;   // the loop at work: libjxl starts one at a time
  JxlParallelRunInit init = nullptr;
  JxlParallelRunFunction func = nullptr;

  static JxlParallelRetCode Init(void* opaque, size_t threads) {
    auto* self = static_cast<Runner*>(opaque);
    return self->init(self->jxl, threads);
  }
  static void Task(void* opaque, uint32_t i, size_t thread) {
    auto* self = static_cast<Runner*>(opaque);
    if (self->budget->Spent()) return;
    BudgetScope scope(self->budget);
    try {
      self->func(self->jxl, i, thread);
    } catch (...) {
      self->budget->spent = true;
    }
  }
  static JxlParallelRetCode Run(void* opaque, void* jxl, JxlParallelRunInit init,
                                JxlParallelRunFunction func, uint32_t start, uint32_t end) {
    auto* self = static_cast<Runner*>(opaque);
    if (self->budget->Spent()) return JXL_PARALLEL_RET_RUNNER_ERROR;
    self->jxl = jxl;
    self->init = init;
    self->func = func;
    JxlParallelRetCode rc = JXL_PARALLEL_RET_SUCCESS;
    if (self->pool) {
      rc = JxlThreadParallelRunner(self->pool, self, Init, Task, start, end);
    } else {
      rc = init(jxl, 1);
      if (rc != JXL_PARALLEL_RET_SUCCESS) return rc;
      for (uint32_t i = start; i < end && !self->budget->spent; ++i) Task(self, i, 0);
    }
    return self->budget->spent ? JXL_PARALLEL_RET_RUNNER_ERROR : rc;
  }
};

// ---------------------------------------------------------------------------
// Splines, curves a JPEG XL file can lay over the picture, cannot be held to a
// budget: their work has no reservation and no call back in it. No camera,
// scanner or encoder writes them (cjxl does not). libjxl is linked statically
// and has all of them in one object file, so with these four functions here that
// file is not linked in, and a picture with splines is refused where they are
// read. If a later libjxl changes the names of some of the four, the link fails;
// if it changes all of them, or what they mean, nothing does, and splines could be
// back unseen. So a new libjxl stops the build here: compare the four with its
// splines.h and Status, and try a picture with splines.
// ---------------------------------------------------------------------------

static_assert(JPEGXL_NUMERIC_VERSION == JPEGXL_COMPUTE_NUMERIC_VERSION(0, 13, 0),
              "a new libjxl: look at the four functions of jxl::Splines again");

namespace jxl {
class BitReader;
struct ColorCorrelation;
class Status {
 public:
  explicit Status(int32_t code) : code_(code) {}
 private:
  int32_t code_;
};
class Splines {
 public:
  void Clear();
  Status Decode(BitReader*, size_t);
  Status InitializeDrawCache(size_t, size_t, const ColorCorrelation&);
  void AddToRow(float* __restrict, float* __restrict, float* __restrict, size_t, size_t,
                size_t) const;
};
static const int32_t kGenericError = 1;  // StatusCode of libjxl's status.h
void Splines::Clear() {}
Status Splines::Decode(BitReader*, size_t) { return Status(kGenericError); }
Status Splines::InitializeDrawCache(size_t, size_t, const ColorCorrelation&) {
  return Status(kGenericError);
}
void Splines::AddToRow(float* __restrict, float* __restrict, float* __restrict, size_t, size_t,
                       size_t) const {}
}  // namespace jxl

// ---------------------------------------------------------------------------
// Box-filter accumulator fed by libjxl's multithreaded image-out callback.
// One shared set of sums with a lock per destination row: a callback call
// delivers one row segment (a few hundred pixels), so the lock is cheap and
// memory stays at one accumulator however many threads the decoder runs.
// ---------------------------------------------------------------------------

struct Downscaler {
  size_t src_w = 0, src_h = 0;    // oriented image size, as the callback sees it
  size_t dst_w = 0, dst_h = 0;
  size_t channels = 4;            // 4 = RGBA, 3 = RGB, 2 = gray + alpha
  size_t step = 1;                // sum every step-th row and column
  size_t cell_w = 1, cell_rem = 0;  // src_w / dst_w, whole part and remainder
  // Per destination pixel: sum(r*a), sum(g*a), sum(b*a), sum(a), count
  // (RGB: sum(r), sum(g), sum(b), unused, count)
  std::vector<uint64_t> sums;
  std::vector<SRWLOCK> row_locks;
  std::atomic<bool> wrote{false};

  void Setup(size_t sw, size_t sh, size_t dw, size_t dh) {
    src_w = sw; src_h = sh; dst_w = dw; dst_h = dh;
    // Nothing is kept per source column or row: a header of 11 bytes can
    // declare a billion of them.
    cell_w = sw / dw;
    cell_rem = sw % dw;
    row_locks.resize(dh);
    for (auto& l : row_locks) InitializeSRWLock(&l);
    sums.assign(dw * dh * 5, 0);
  }

  // libjxl may call this more than once per image (it did for lossless and
  // alpha images in 0.12), so it must not clear what earlier calls delivered.
  static void* Init(void* opaque, size_t, size_t) { return opaque; }

  static void Run(void* opaque, size_t, size_t x, size_t y, size_t n, const void* pixels) {
    auto* self = static_cast<Downscaler*>(opaque);
    const size_t step = self->step;
    if (y >= self->src_h || x >= self->src_w || y % step) return;
    const size_t dst_w = self->dst_w;
    const size_t dy = y * self->dst_h / self->src_h;
    uint64_t* row = self->sums.data() + dy * dst_w * 5;
    const size_t ch = self->channels;
    const size_t first = (x + step - 1) / step * step;  // first sampled column
    const uint8_t* p = static_cast<const uint8_t*>(pixels) + (first - x) * ch;
    const size_t end = std::min(x + n, self->src_w);
    // Source column i belongs to destination column i * dst_w / src_w, so
    // column dx ends before `next` = ceil((dx + 1) * src_w / dst_w). `next` is
    // carried on by whole part and remainder: one division per call, not per
    // column.
    size_t dx = first * dst_w / self->src_w;
    const size_t edge = (dx + 1) * self->src_w + dst_w - 1;
    size_t next = edge / dst_w, rem = edge % dst_w;
    AcquireSRWLockExclusive(&self->row_locks[dy]);
    for (size_t i = first; i < end; ++dx) {
      const size_t stop = std::min(next, end);
      uint64_t c0 = 0, c1 = 0, c2 = 0, alpha = 0, count = 0;
      if (ch == 3) {
        for (; i < stop; i += step, p += 3 * step) {
          c0 += p[0]; c1 += p[1]; c2 += p[2]; ++count;
        }
      } else if (ch == 4) {
        for (; i < stop; i += step, p += 4 * step) {
          const uint64_t a = p[3];
          c0 += p[0] * a; c1 += p[1] * a; c2 += p[2] * a; alpha += a; ++count;
        }
      } else {
        for (; i < stop; i += step, p += 2 * step) {
          const uint64_t a = p[1];
          c0 += p[0] * a; alpha += a; ++count;
        }
        c1 = c2 = c0;
      }
      uint64_t* s = row + dx * 5;
      s[0] += c0; s[1] += c1; s[2] += c2; s[3] += alpha; s[4] += count;
      next += self->cell_w;
      rem += self->cell_rem;
      if (rem >= dst_w) { rem -= dst_w; ++next; }
    }
    ReleaseSRWLockExclusive(&self->row_locks[dy]);
    self->wrote = true;
  }

  static void Destroy(void*) {}

  // Premultiplied top-down BGRA, as a 32-bit DIB section wants it.
  HBITMAP ToBitmap() const {
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(dst_w);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(dst_h);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) return nullptr;
    uint8_t* out = static_cast<uint8_t*>(bits);
    const size_t n = dst_w * dst_h;
    for (size_t i = 0; i < n; ++i) {
      const uint64_t* t = sums.data() + i * 5;
      uint8_t* o = out + i * 4;
      if (t[4] == 0) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
      if (channels == 3) {
        o[0] = static_cast<uint8_t>((t[2] + t[4] / 2) / t[4]);
        o[1] = static_cast<uint8_t>((t[1] + t[4] / 2) / t[4]);
        o[2] = static_cast<uint8_t>((t[0] + t[4] / 2) / t[4]);
        o[3] = 255;
        continue;
      }
      const uint64_t d = t[4] * 255;  // premultiplied: sum(c*a) / (count*255)
      o[0] = static_cast<uint8_t>((t[2] + d / 2) / d);
      o[1] = static_cast<uint8_t>((t[1] + d / 2) / d);
      o[2] = static_cast<uint8_t>((t[0] + d / 2) / d);
      o[3] = static_cast<uint8_t>((t[3] + t[4] / 2) / t[4]);
    }
    return bmp;
  }
};

// ---------------------------------------------------------------------------
// One kind of color profile comes out of libjxl with half the light: RGB with a
// 16-bit table ('mft2') that ends in XYZ, as SilverFast gives film scans. Such a
// table stores 1.0 as 32768; libjxl's color engine (skcms, in 0.13.0) takes it
// for 65535. It reads the newer form of the same table ('mAB ') right, so it is
// handed the profile with its table in that form. The numbers are the same, and
// stay right with an engine that reads both. Every other profile reaches the
// engine untouched.
//
// This is for pixels stored as they were (lossless, or a JPEG inside): in a lossy
// file the same mistake was made when it was written, and cannot be seen here.
// ---------------------------------------------------------------------------

static uint32_t Be32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

static void Put32(std::vector<uint8_t>* v, uint32_t x) {
  for (int shift = 24; shift >= 0; shift -= 8) v->push_back(static_cast<uint8_t>(x >> shift));
}

static void PadTo4(std::vector<uint8_t>* v) { v->resize((v->size() + 3) & ~size_t(3)); }

// A curve of `n` 16-bit entries; with none it is a straight line.
static void PutCurve(std::vector<uint8_t>* v, const uint8_t* entries, uint32_t n) {
  static const uint8_t kType[8] = {'c', 'u', 'r', 'v'};
  v->insert(v->end(), kType, kType + 8);
  Put32(v, n);
  v->insert(v->end(), entries, entries + size_t(2) * n);
  PadTo4(v);
}

// The profile with its table in the newer form. Empty when it is of any other
// kind, or damaged.
static std::vector<uint8_t> RewriteXyzTable(const uint8_t* icc, size_t size) {
  if (size < 132 || std::memcmp(icc + 16, "RGB XYZ ", 8)) return {};
  const uint64_t end = Be32(icc), tags = Be32(icc + 128);
  if (end > size || 132 + tags * 12 > end) return {};
  // The table the engine takes: A2B0, else A2B1; the first of that name.
  uint64_t entry = 0;
  for (const char* name : {"A2B0", "A2B1"})
    for (uint64_t i = 132; !entry && i < 132 + tags * 12; i += 12)
      if (!std::memcmp(icc + i, name, 4)) entry = i;
  if (!entry) return {};
  const uint64_t pos = Be32(icc + entry + 4), len = Be32(icc + entry + 8);
  if (pos > end || len > end - pos || len < 52) return {};
  const uint8_t* t = icc + pos;  // 3 channels in, 3 out
  if (std::memcmp(t, "mft2", 4) || t[8] != 3 || t[9] != 3) return {};
  const uint32_t grid = t[10], n_in = Be32(t + 48) >> 16, n_out = Be32(t + 48) & 0xffff;
  if (grid < 2 || n_in < 2 || n_in > 4096 || n_out < 2 || n_out > 4096) return {};
  const uint32_t lut_bytes = 6 * grid * grid * grid;
  if (52 + 6 * n_in + lut_bytes + 6 * n_out > len) return {};
  const uint8_t* in = t + 52;
  const uint8_t* lut = in + 6 * n_in;
  const uint8_t* out = lut + lut_bytes;

  std::vector<uint8_t> v;
  v.reserve(static_cast<size_t>(end) + 6 * n_in + lut_bytes + 6 * n_out + 256);
  v.assign(icc, icc + end);
  PadTo4(&v);
  const size_t tag = v.size();
  const auto set32 = [&v](size_t at, size_t x) {
    for (int i = 3; i >= 0; --i, x >>= 8) v[at + i] = static_cast<uint8_t>(x);
  };
  static const uint8_t kHead[32] = {'m', 'A', 'B', ' ', 0, 0, 0, 0, 3, 3};
  v.insert(v.end(), kHead, kHead + 32);  // the five offsets are set below
  set32(tag + 12, v.size() - tag);  // last curves: straight lines
  for (int i = 0; i < 3; ++i) PutCurve(&v, nullptr, 0);
  set32(tag + 16, v.size() - tag);  // matrix: changes nothing, but must be there
  for (int i = 0; i < 12; ++i) Put32(&v, i % 4 || i > 8 ? 0 : 0x10000);
  set32(tag + 20, v.size() - tag);  // the curves after the table
  for (uint32_t i = 0; i < 3; ++i) PutCurve(&v, out + 2 * n_out * i, n_out);
  set32(tag + 24, v.size() - tag);  // the table: points a side, 2 bytes a number
  for (int i = 0; i < 16; ++i) v.push_back(i < 3 ? static_cast<uint8_t>(grid) : 0);
  Put32(&v, 2u << 24);
  v.insert(v.end(), lut, lut + lut_bytes);
  PadTo4(&v);
  set32(tag + 28, v.size() - tag);  // the curves before the table
  for (uint32_t i = 0; i < 3; ++i) PutCurve(&v, in + 2 * n_in * i, n_in);
  set32(static_cast<size_t>(entry) + 4, tag);
  set32(static_cast<size_t>(entry) + 8, v.size() - tag);
  set32(0, v.size());
  return v;
}

// libjxl's color engine, but for such a profile. Must outlive the decoder: the
// engine keeps pointers into the profile it was given.
struct ColorEngine {
  std::vector<uint8_t> icc;

  JxlCmsInterface Interface() {
    JxlCmsInterface cms = *JxlGetDefaultCms();
    cms.init = Init;
    cms.init_data = this;
    return cms;
  }

  // Called more than once for a picture, always with the file's one profile.
  static void* Init(void* opaque, size_t threads, size_t pixels, const JxlColorProfile* from,
                    const JxlColorProfile* to, float intensity_target) {
    auto* self = static_cast<ColorEngine*>(opaque);
    const JxlCmsInterface* engine = JxlGetDefaultCms();
    try {
      if (self->icc.empty()) self->icc = RewriteXyzTable(from->icc.data, from->icc.size);
    } catch (const std::bad_alloc&) {  // the budget is spent: no picture comes of this
    }
    if (!self->icc.empty()) {
      JxlColorProfile rewritten = *from;
      rewritten.icc.data = self->icc.data();
      rewritten.icc.size = self->icc.size();
      void* transform = engine->init(engine->init_data, threads, pixels, &rewritten, to,
                                     intensity_target);
      if (transform) return transform;
    }
    return engine->init(engine->init_data, threads, pixels, from, to, intensity_target);
  }
};

// The most memory a picture of so many pixels in so many bytes of file may take.
static int64_t MemoryFor(uint64_t pixels, uint64_t file_size) {
  MEMORYSTATUSEX m = {sizeof(m)};
  GlobalMemoryStatusEx(&m);  // installed, not free: a picture comes always or never
  const uint64_t half = std::clamp<uint64_t>(m.ullTotalPhys / 2, MEMORY_SMALL, MEMORY_MOST);
  return static_cast<int64_t>(std::min({MEMORY_BASE + MEMORY_PER_PIXEL * pixels,
                                        MEMORY_SMALL + MEMORY_PER_FILE_BYTE * file_size, half}));
}

// Decodes `stream` into a thumbnail whose long side is at most `cx`. `buf`
// holds the first bytes of a stream that could not go back to its start, and
// is empty for every other.
static HRESULT DecodeThumbnail(IStream* stream, std::vector<uint8_t> buf, UINT cx,
                               Budget* budget, HBITMAP* out_bmp, WTS_ALPHATYPE* out_alpha) {
  if (cx == 0) return E_INVALIDARG;
  LARGE_INTEGER zero = {};
  if (buf.empty()) stream->Seek(zero, STREAM_SEEK_SET, nullptr);
  STATSTG stat = {};
  const bool have_size = SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME));
  // Held to a terabyte, as the pixels below: the sums of the budget cannot wrap.
  const uint64_t file_size = have_size ? std::min<uint64_t>(stat.cbSize.QuadPart, 1ull << 40) : 0;
  ColorEngine color;
  Runner run;
  run.budget = budget;
  const JxlMemoryManager manager = {budget, Budget::Alloc, Budget::Free};

  struct Cleanup {
    JxlDecoder* dec = nullptr; void* pool = nullptr;
    ~Cleanup() {
      if (dec) JxlDecoderDestroy(dec);
      if (pool) JxlThreadParallelRunnerDestroy(pool);
    }
  } cleanup;
  const size_t threads =
      std::min(MAX_THREADS, JxlThreadParallelRunnerDefaultNumWorkerThreads());
  if (threads > 1) {
    // The pool starts its threads one by one, and an exception between two of
    // them ends the process: it is made outside the budget.
    BudgetScope none(nullptr);
    run.pool = cleanup.pool = JxlThreadParallelRunnerCreate(nullptr, threads);
  }
  JxlDecoder* const dec = cleanup.dec = JxlDecoderCreate(&manager);
  if (!dec) return E_OUTOFMEMORY;
  const uint64_t ms = std::clamp(WAIT_PER_FILE_MB_MS * (file_size >> 20), WAIT_LEAST_MS,
                                 WAIT_MOST_MS);
  budget->end = Now() + ms * 10000;

  if (JxlDecoderSetParallelRunner(dec, Runner::Run, &run) != JXL_DEC_SUCCESS ||
      JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING |
                                         JXL_DEC_FRAME_PROGRESSION | JXL_DEC_FULL_IMAGE) !=
          JXL_DEC_SUCCESS)
    return E_FAIL;
  JxlDecoderSetProgressiveDetail(dec, kDC);
  JxlDecoderSetCms(dec, color.Interface());
  JxlDecoderSetUnpremultiplyAlpha(dec, JXL_TRUE);

  Downscaler ds;
  JxlBasicInfo info = {};
  bool use_dc = false, have_info = false, have_output = false, input_set = false, eof = false;
  ULONG chunk = READ_FIRST_MIN;
  if (have_size)
    chunk = static_cast<ULONG>(
        std::clamp<unsigned long long>(stat.cbSize.QuadPart / READ_FIRST_DIVISOR,
                                       READ_FIRST_MIN, READ_FIRST_MAX));
  unsigned long long total_read = 0;

  for (;;) {
    const JxlDecoderStatus st = JxlDecoderProcessInput(dec);
    if (st == JXL_DEC_ERROR || budget->Spent()) return E_FAIL;

    if (st == JXL_DEC_NEED_MORE_INPUT) {
      const size_t keep = input_set ? JxlDecoderReleaseInput(dec) : buf.size();
      if (keep) std::memmove(buf.data(), buf.data() + buf.size() - keep, keep);
      ULONG got = 0;
      if (!eof) {
        // A full decode reads big; while the DC may be near, each read doubles.
        if (have_info && !use_dc) chunk = READ_CHUNK_MAX;
        else if (total_read) chunk = std::min(chunk * 2, READ_CHUNK_MAX);
        buf.resize(keep + chunk);
        const uint64_t before = Now();
        if (FAILED(stream->Read(buf.data() + keep, chunk, &got))) got = 0;
        budget->end += Now() - before;  // a slow disk or network costs no work
        if (got == 0) eof = true;
        total_read += got;
      }
      buf.resize(keep + got);
      if (got == 0) {
        // Truncated file: show whatever the decoder can render so far.
        if (have_output && JxlDecoderFlushImage(dec) == JXL_DEC_SUCCESS && ds.wrote) break;
        return E_FAIL;
      }
      JxlDecoderSetInput(dec, buf.data(), buf.size());
      input_set = true;
      continue;
    }

    if (st == JXL_DEC_BASIC_INFO) {
      if (JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS) return E_FAIL;
      size_t w = info.xsize, h = info.ysize;
      if (info.orientation >= JXL_ORIENT_TRANSPOSE) std::swap(w, h);
      if (w == 0 || h == 0) return E_FAIL;
      const uint64_t pixels = std::min<uint64_t>(static_cast<uint64_t>(w) * h, 1ull << 40);
      budget->most = MemoryFor(pixels, file_size);
      const size_t long_side = std::max(w, h);
      const size_t target = std::min<size_t>(cx, long_side);
      size_t dw, dh;
      if (w >= h) { dw = target; dh = std::max<size_t>(1, (h * target + w / 2) / w); }
      else        { dh = target; dw = std::max<size_t>(1, (w * target + h / 2) / h); }
      ds.channels = info.num_color_channels == 1 ? 2 : info.alpha_bits ? 4 : 3;
      ds.Setup(w, h, dw, dh);
      use_dc = (long_side + 7) / 8 >= DC_MIN_RATIO * target && long_side > target;
      have_info = true;
      continue;
    }

    if (st == JXL_DEC_COLOR_ENCODING) {
      // sRGB, filled by hand: JxlColorEncodingSetToSRGB lives in the encoder
      // library and would pull it into the DLL.
      JxlColorEncoding srgb = {};
      srgb.color_space =
          info.num_color_channels == 1 ? JXL_COLOR_SPACE_GRAY : JXL_COLOR_SPACE_RGB;
      srgb.white_point = JXL_WHITE_POINT_D65;
      srgb.primaries = JXL_PRIMARIES_SRGB;
      srgb.transfer_function = JXL_TRANSFER_FUNCTION_SRGB;
      srgb.rendering_intent = JXL_RENDERING_INTENT_PERCEPTUAL;
      JxlDecoderSetOutputColorProfile(dec, &srgb, nullptr, 0);  // best effort
      continue;
    }

    if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
      JxlPixelFormat fmt = {static_cast<uint32_t>(ds.channels), JXL_TYPE_UINT8,
                            JXL_NATIVE_ENDIAN, 0};
      if (JxlDecoderSetMultithreadedImageOutCallback(dec, &fmt, Downscaler::Init,
                                                     Downscaler::Run, Downscaler::Destroy,
                                                     &ds) != JXL_DEC_SUCCESS)
        return E_FAIL;
      have_output = true;
      continue;
    }

    if (st == JXL_DEC_FRAME_PROGRESSION) {
      if (use_dc) {
        // Only the DC is rendered here (a lossless file never gets this far,
        // so its real full-resolution pixels are all summed).
        ds.step = std::max<size_t>(1, std::min({DC_SAMPLE_STEP, ds.src_w / ds.dst_w,
                                                ds.src_h / ds.dst_h}));
        if (JxlDecoderFlushImage(dec) == JXL_DEC_SUCCESS && ds.wrote) break;
        ds.step = 1;  // no DC after all: the full decode that follows sums every pixel
      }
      continue;
    }

    if (st == JXL_DEC_FULL_IMAGE) break;  // first frame of an animation is enough
    if (st == JXL_DEC_SUCCESS) {
      if (ds.wrote) break;
      return E_FAIL;
    }
  }

  if (!ds.wrote || budget->Spent()) return E_FAIL;
  HBITMAP bmp = ds.ToBitmap();
  if (!bmp) return E_OUTOFMEMORY;
  *out_bmp = bmp;
  *out_alpha = info.alpha_bits ? WTSAT_ARGB : WTSAT_RGB;
  return S_OK;
}

// ---------------------------------------------------------------------------
// Thumbnail box written by jxl-photo (EXPLORER_THUMBNAIL, v2.16.0+): an ISO
// BMFF `uuid` box with jxl-photo's UUID, whose payload is
//   "jxlphoto-thumbnail:v1:<bytes>:<fnv>\n" + a JPEG (sRGB, 768 px long side)
// The fingerprint names the codestream the JPEG was made from: its length and
// the FNV-1a 64 hash of its first 64 KiB. The JPEG is shown only while that
// still matches the file's codestream (an edit that re-encoded the pixels and
// kept the box would leave a stale one) and only when it is at least as large
// as asked. Anything else — no container, no box, a stale fingerprint, a parse
// or decode problem — falls back to the normal decode.
// ---------------------------------------------------------------------------

static const uint8_t kThumbBoxUuid[16] = {0x4e, 0x0b, 0x40, 0x16, 0xf5, 0x1c, 0x47, 0x3d,
                                          0x96, 0x69, 0xbc, 0x35, 0xae, 0xbe, 0x3c, 0x16};
static const char kThumbBoxMarker[] = "jxlphoto-thumbnail:v1:";
static const size_t kFingerprintHead = 65536;
static const uint64_t kThumbBoxMax = 16 * 1024 * 1024;   // a larger box is not ours

// The walk gives up (and the file is decoded, as one without the box) after
// this many boxes: a file can hold millions of empty ones, and each costs two
// reads. An ordinary file has under ten. The most come from cjxl
// --output_mode=2, one `jxlp` box per 256 px group: 2,854 for 180 megapixels,
// about 33,000 for 2,100.
static const uint32_t kMaxBoxes = 65536;

// What the stored JPEG may ask of Windows' decoder; past these it is not
// jxl-photo's, and the file is decoded instead. A progressive JPEG of 17 KB
// that declares 65,500 px squared took 12 GB, and one of 130 KB with 2,000
// scans 99 s. jxl-photo writes one scan and at most 2048 px (768 unless
// changed); an ordinary progressive JPEG has about ten scans.
static const UINT kStoredSideMax = 4096;
static const int kStoredScansMax = 32;

static bool ReadAt(IStream* s, uint64_t pos, void* dst, ULONG n) {
  LARGE_INTEGER li;
  li.QuadPart = static_cast<LONGLONG>(pos);
  if (FAILED(s->Seek(li, STREAM_SEEK_SET, nullptr))) return false;
  ULONG got = 0;
  return SUCCEEDED(s->Read(dst, n, &got)) && got == n;
}

// Walks the container's boxes with seeks: the thumbnail box (recorded
// fingerprint + JPEG) and the codestream's length and first 64 KiB, from
// which the actual fingerprint is computed. False when there is no box. A
// stream that cannot go back after the first two bytes is left there, with
// those bytes in `taken`: the walk needs seeks, the decode does not.
static bool ReadThumbnailBox(IStream* s, std::vector<uint8_t>* taken, std::string* recorded,
                             std::string* actual, std::vector<uint8_t>* jpeg) {
  STATSTG stat = {};
  if (FAILED(s->Stat(&stat, STATFLAG_NONAME))) return false;
  // Offsets go to Seek as signed numbers. From here on pos <= end holds, so a
  // size from the file is compared with what is left, never added first.
  const uint64_t end = std::min<uint64_t>(stat.cbSize.QuadPart, INT64_MAX);
  uint8_t sig[2];
  if (!ReadAt(s, 0, sig, 2)) return false;
  LARGE_INTEGER zero = {};
  if (FAILED(s->Seek(zero, STREAM_SEEK_SET, nullptr))) {
    taken->assign(sig, sig + 2);
    return false;
  }
  if (sig[0] == 0xff && sig[1] == 0x0a) return false;  // bare

  std::vector<uint8_t> head;
  uint64_t cs_len = 0, pos = 0;
  bool have_cs = false, have_box = false;
  const size_t mlen = sizeof(kThumbBoxMarker) - 1;
  for (uint32_t boxes = 0; end - pos >= 8; ++boxes) {
    if (boxes == kMaxBoxes) return false;
    uint8_t h[16];
    if (!ReadAt(s, pos, h, 8)) return false;
    uint64_t size = Be32(h);
    uint64_t hdr = 8;
    if (size == 1) {
      if (!ReadAt(s, pos + 8, h + 8, 8)) return false;
      size = 0;
      for (int i = 8; i < 16; ++i) size = (size << 8) | h[i];
      hdr = 16;
    } else if (size == 0) {
      size = end - pos;
    }
    if (size < hdr || size > end - pos) return false;  // a 64-bit size could wrap a sum
    const uint64_t payload = size - hdr;
    const bool jxlc = !std::memcmp(h + 4, "jxlc", 4), jxlp = !std::memcmp(h + 4, "jxlp", 4);
    if ((jxlc || jxlp) && payload >= (jxlp ? 4u : 0u)) {
      const uint64_t skip = jxlp ? 4 : 0, n = payload - skip;
      cs_len += n;
      have_cs = true;
      if (head.size() < kFingerprintHead && n) {
        const size_t take = static_cast<size_t>(
            std::min<uint64_t>(n, kFingerprintHead - head.size()));
        const size_t old = head.size();
        head.resize(old + take);
        if (!ReadAt(s, pos + hdr + skip, head.data() + old, static_cast<ULONG>(take)))
          return false;
      }
    } else if (!have_box && !std::memcmp(h + 4, "uuid", 4) && payload > 16 + mlen &&
               payload <= kThumbBoxMax) {
      uint8_t id[16];
      if (!ReadAt(s, pos + hdr, id, 16)) return false;
      if (!std::memcmp(id, kThumbBoxUuid, 16)) {
        std::vector<uint8_t> data(static_cast<size_t>(payload - 16));
        if (!ReadAt(s, pos + hdr + 16, data.data(), static_cast<ULONG>(data.size())))
          return false;
        if (std::memcmp(data.data(), kThumbBoxMarker, mlen)) return false;
        const auto nl = std::find(data.begin() + mlen, data.end(), uint8_t('\n'));
        if (nl == data.end() || nl - (data.begin() + mlen) > 64) return false;
        recorded->assign(data.begin() + mlen, nl);
        jpeg->assign(nl + 1, data.end());
        have_box = true;
      }
    }
    pos += size;
  }
  if (!have_box || !have_cs || jpeg->size() < 4) return false;

  uint64_t hash = 0xcbf29ce484222325ull;
  for (uint8_t b : head) hash = (hash ^ b) * 0x100000001b3ull;
  char buf[64];
  snprintf(buf, sizeof(buf), "%llu:%016llx", static_cast<unsigned long long>(cs_len),
           static_cast<unsigned long long>(hash));
  *actual = buf;
  return true;
}

// Reads the JPEG's markers up to its frame header for the size, and counts the
// scans: 0xFF 0xDA is always a marker inside the compressed data. They are
// counted over the whole file: none is missed if Windows reads the markers in
// another way than this.
static bool SaneJpeg(const std::vector<uint8_t>& j) {
  const size_t n = j.size();
  if (n < 4 || j[0] != 0xff || j[1] != 0xd8) return false;
  size_t i = 2;
  for (;;) {
    if (n - i < 9 || j[i] != 0xff) return false;
    const uint8_t m = j[i + 1];
    if (m == 0xff) { ++i; continue; }  // fill byte
    // Frame headers are C0 to CF, but for C4, C8 and CC.
    if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) break;
    // D0 to D9 have no length (Windows reads on right behind D0 to D7), and none
    // belongs here.
    if (m < 0xc0 || (m >= 0xd0 && m <= 0xda)) return false;
    const size_t len = (size_t(j[i + 2]) << 8) | j[i + 3];
    if (len < 2 || len > n - i - 2) return false;
    i += 2 + len;
  }
  const UINT h = (UINT(j[i + 5]) << 8) | j[i + 6], w = (UINT(j[i + 7]) << 8) | j[i + 8];
  if (w == 0 || h == 0 || w > kStoredSideMax || h > kStoredSideMax) return false;
  int scans = 0;
  for (i = 2; i + 1 < n; ++i)
    if (j[i] == 0xff && j[i + 1] == 0xda && ++scans > kStoredScansMax) return false;
  return scans > 0;
}

// S_OK with the thumbnail; S_FALSE (or an error) to fall back to the decode.
static HRESULT TryThumbnailBox(IStream* stream, std::vector<uint8_t>* taken, UINT cx,
                               HBITMAP* out_bmp, WTS_ALPHATYPE* out_alpha) {
  std::string recorded, actual;
  std::vector<uint8_t> jpeg;
  if (!ReadThumbnailBox(stream, taken, &recorded, &actual, &jpeg)) return S_FALSE;
  if (recorded != actual) return S_FALSE;  // stale: the pixels changed since
  if (!SaneJpeg(jpeg)) return S_FALSE;

  IWICImagingFactory* wic = nullptr;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&wic))))
    return S_FALSE;
  HRESULT hr = S_FALSE;
  IStream* mem = SHCreateMemStream(jpeg.data(), static_cast<UINT>(jpeg.size()));
  IWICBitmapDecoder* decoder = nullptr;
  IWICBitmapFrameDecode* frame = nullptr;
  IWICBitmapScaler* scaler = nullptr;
  IWICFormatConverter* conv = nullptr;
  UINT w = 0, h = 0;
  if (mem &&
      // The JPEG decoder by name: a box that holds something else must not
      // reach whatever other image codecs this Windows has.
      SUCCEEDED(wic->CreateDecoder(GUID_ContainerFormatJpeg, &GUID_VendorMicrosoftBuiltIn,
                                   &decoder)) &&
      SUCCEEDED(decoder->Initialize(mem, WICDecodeMetadataCacheOnDemand)) &&
      SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w &&
      h && std::max(w, h) >= cx && std::max(w, h) <= kStoredSideMax) {
    UINT dw, dh;
    if (w >= h) { dw = cx; dh = std::max<UINT>(1, (h * cx + w / 2) / w); }
    else        { dh = cx; dw = std::max<UINT>(1, (w * cx + h / 2) / h); }
    IWICBitmapSource* src = frame;
    if ((dw != w || dh != h) && SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
        SUCCEEDED(scaler->Initialize(frame, dw, dh, WICBitmapInterpolationModeFant)))
      src = scaler;
    else { dw = w; dh = h; }
    if (SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                   nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
      BITMAPINFO bmi = {};
      bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bmi.bmiHeader.biWidth = static_cast<LONG>(dw);
      bmi.bmiHeader.biHeight = -static_cast<LONG>(dh);
      bmi.bmiHeader.biPlanes = 1;
      bmi.bmiHeader.biBitCount = 32;
      bmi.bmiHeader.biCompression = BI_RGB;
      void* bits = nullptr;
      HBITMAP bmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
      if (bmp && SUCCEEDED(conv->CopyPixels(nullptr, dw * 4, dw * dh * 4,
                                            static_cast<BYTE*>(bits)))) {
        *out_bmp = bmp;
        *out_alpha = WTSAT_RGB;
        hr = S_OK;
      } else if (bmp) {
        DeleteObject(bmp);
      }
    }
  }
  if (conv) conv->Release();
  if (scaler) scaler->Release();
  if (frame) frame->Release();
  if (decoder) decoder->Release();
  if (mem) mem->Release();
  wic->Release();
  return hr;
}

// ---------------------------------------------------------------------------
// COM objects
// ---------------------------------------------------------------------------

class JxlThumbProvider : public IThumbnailProvider, public IInitializeWithStream {
 public:
  JxlThumbProvider() { ++g_locks; }
  ~JxlThumbProvider() {
    if (stream_) stream_->Release();
    --g_locks;
  }

  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    static const QITAB qit[] = {
        QITABENT(JxlThumbProvider, IThumbnailProvider),
        QITABENT(JxlThumbProvider, IInitializeWithStream),
        {nullptr, 0},
    };
    return QISearch(this, qit, riid, ppv);
  }
  IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  IFACEMETHODIMP_(ULONG) Release() override {
    const long r = --refs_;
    if (r == 0) delete this;
    return r;
  }

  IFACEMETHODIMP Initialize(IStream* stream, DWORD) override {
    if (stream_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
    if (!stream) return E_INVALIDARG;
    stream_ = stream;
    stream_->AddRef();
    return S_OK;
  }

  IFACEMETHODIMP GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* pdwAlpha) override {
    if (!phbmp || !pdwAlpha) return E_POINTER;
    *phbmp = nullptr;
    *pdwAlpha = WTSAT_UNKNOWN;
    if (!stream_) return E_UNEXPECTED;
    try {
      Budget budget;
      BudgetScope scope(&budget);
      std::vector<uint8_t> taken;
      if (TryThumbnailBox(stream_, &taken, cx, phbmp, pdwAlpha) == S_OK) return S_OK;
      return DecodeThumbnail(stream_, std::move(taken), cx, &budget, phbmp, pdwAlpha);
    } catch (const std::bad_alloc&) {
      return E_OUTOFMEMORY;
    } catch (...) {
      return E_FAIL;
    }
  }

 private:
  std::atomic<long> refs_{1};
  IStream* stream_ = nullptr;
};

class ClassFactory : public IClassFactory {
 public:
  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    static const QITAB qit[] = {QITABENT(ClassFactory, IClassFactory), {nullptr, 0}};
    return QISearch(this, qit, riid, ppv);
  }
  IFACEMETHODIMP_(ULONG) AddRef() override { ++g_locks; return 2; }
  IFACEMETHODIMP_(ULONG) Release() override { --g_locks; return 1; }

  IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
    *ppv = nullptr;
    if (outer) return CLASS_E_NOAGGREGATION;
    auto* p = new (std::nothrow) JxlThumbProvider();
    if (!p) return E_OUTOFMEMORY;
    const HRESULT hr = p->QueryInterface(riid, ppv);
    p->Release();
    return hr;
  }
  IFACEMETHODIMP LockServer(BOOL lock) override {
    if (lock) ++g_locks; else --g_locks;
    return S_OK;
  }
};

static ClassFactory g_factory;

// ---------------------------------------------------------------------------
// DLL exports
// ---------------------------------------------------------------------------

BOOL APIENTRY DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_module = instance;
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (!IsEqualCLSID(clsid, CLSID_JxlThumb)) return CLASS_E_CLASSNOTAVAILABLE;
  return g_factory.QueryInterface(riid, ppv);
}

STDAPI DllCanUnloadNow() { return g_locks == 0 ? S_OK : S_FALSE; }

static LSTATUS SetString(HKEY root, const wchar_t* subkey, const wchar_t* name,
                         const wchar_t* value) {
  HKEY key;
  LSTATUS rc = RegCreateKeyExW(root, subkey, 0, nullptr, REG_OPTION_NON_VOLATILE,
                               KEY_SET_VALUE, nullptr, &key, nullptr);
  if (rc != ERROR_SUCCESS) return rc;
  rc = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value),
                      static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  return rc;
}

// Per-user registration: HKCU\Software\Classes overrides HKLM for this user only.
STDAPI DllRegisterServer() {
  wchar_t path[MAX_PATH * 4];
  const DWORD n = GetModuleFileNameW(g_module, path, ARRAYSIZE(path));
  if (n == 0 || n >= ARRAYSIZE(path)) return HRESULT_FROM_WIN32(GetLastError());

  wchar_t clsid_key[128], inproc_key[160], ext_key[160];
  wsprintfW(clsid_key, L"Software\\Classes\\CLSID\\%s", kClsidStr);
  wsprintfW(inproc_key, L"%s\\InprocServer32", clsid_key);
  wsprintfW(ext_key, L"Software\\Classes\\%s\\ShellEx\\%s", kExtension, kThumbnailHandlerIid);

  LSTATUS rc = SetString(HKEY_CURRENT_USER, clsid_key, nullptr, kDescription);
  if (rc == ERROR_SUCCESS) rc = SetString(HKEY_CURRENT_USER, inproc_key, nullptr, path);
  if (rc == ERROR_SUCCESS)
    rc = SetString(HKEY_CURRENT_USER, inproc_key, L"ThreadingModel", L"Apartment");
  if (rc == ERROR_SUCCESS) rc = SetString(HKEY_CURRENT_USER, ext_key, nullptr, kClsidStr);
  if (rc != ERROR_SUCCESS) return HRESULT_FROM_WIN32(rc);

  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return S_OK;
}

// Deletes `subkey` only when it has neither subkeys nor values, so nothing
// another program stored there goes with it.
static void DeleteKeyIfEmpty(HKEY root, const wchar_t* subkey) {
  HKEY key;
  if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) return;
  DWORD subkeys = 1, values = 1;
  const LSTATUS rc = RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subkeys, nullptr,
                                      nullptr, &values, nullptr, nullptr, nullptr, nullptr);
  RegCloseKey(key);
  if (rc == ERROR_SUCCESS && subkeys == 0 && values == 0) RegDeleteKeyW(root, subkey);
}

STDAPI DllUnregisterServer() {
  wchar_t clsid_key[128], ext_key[160];
  wsprintfW(clsid_key, L"Software\\Classes\\CLSID\\%s", kClsidStr);
  wsprintfW(ext_key, L"Software\\Classes\\%s\\ShellEx\\%s", kExtension, kThumbnailHandlerIid);

  // Remove the .jxl handler entry only while it still points at us.
  wchar_t current[64] = {};
  DWORD size = sizeof(current);
  if (RegGetValueW(HKEY_CURRENT_USER, ext_key, nullptr, RRF_RT_REG_SZ, nullptr, current,
                   &size) == ERROR_SUCCESS &&
      _wcsicmp(current, kClsidStr) == 0)
    RegDeleteTreeW(HKEY_CURRENT_USER, ext_key);
  RegDeleteTreeW(HKEY_CURRENT_USER, clsid_key);

  // The keys registration created on the way, if nothing else uses them.
  wchar_t shellex_key[96], ext_root[64];
  wsprintfW(shellex_key, L"Software\\Classes\\%s\\ShellEx", kExtension);
  wsprintfW(ext_root, L"Software\\Classes\\%s", kExtension);
  DeleteKeyIfEmpty(HKEY_CURRENT_USER, shellex_key);
  DeleteKeyIfEmpty(HKEY_CURRENT_USER, ext_root);

  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return S_OK;
}
