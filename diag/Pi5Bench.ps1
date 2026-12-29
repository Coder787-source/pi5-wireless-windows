# Simple CPU, memory and disk benchmark for the Pi 5 (no extra tools needed). Writes a 1 GiB temp file on the system drive.
Add-Type -TypeDefinition @'
using System; using System.Diagnostics; using System.IO; using System.Runtime.InteropServices; using System.Security.Cryptography; using System.Threading; using Microsoft.Win32.SafeHandles;
public static class Pi5Bench {
  public static double Sha(int threads, int mbPerThread) {
    var sw = Stopwatch.StartNew(); var ts = new Thread[threads];
    for (int i = 0; i < threads; i++) { ts[i] = new Thread(() => { byte[] b = new byte[1 << 20]; new Random(1).NextBytes(b); using (var h = SHA256.Create()) for (int k = 0; k < mbPerThread; k++) h.ComputeHash(b); }); ts[i].Start(); }
    foreach (var t in ts) t.Join();
    return (double)threads * mbPerThread / sw.Elapsed.TotalSeconds;
  }
  public static double Mem() {
    int n = 256 << 20; byte[] a = new byte[n], b = new byte[n]; new Random(2).NextBytes(a);
    Buffer.BlockCopy(a, 0, b, 0, n); var sw = Stopwatch.StartNew(); int reps = 8;
    for (int i = 0; i < reps; i++) Buffer.BlockCopy(a, 0, b, 0, n);
    return (double)n * reps / sw.Elapsed.TotalSeconds / 1e9;
  }
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool ReadFile(SafeFileHandle h, IntPtr buf, uint n, out uint read, IntPtr ov);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool WriteFile(SafeFileHandle h, IntPtr buf, uint n, out uint wr, IntPtr ov);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool SetFilePointerEx(SafeFileHandle h, long d, out long np, uint m);
  public static string Disk(string path) {
    const uint GENERIC_RW = 0xC0000000; const uint NOBUF_WT = 0x20000000 | 0x80000000; // NO_BUFFERING | WRITE_THROUGH
    int blk = 1 << 20; long total = 1L << 30;
    IntPtr raw = Marshal.AllocHGlobal(blk + 4096); IntPtr buf = (IntPtr)(((long)raw + 4095) & ~4095L);
    byte[] fill = new byte[blk]; new Random(3).NextBytes(fill); Marshal.Copy(fill, 0, buf, blk);
    string res;
    using (SafeFileHandle h = CreateFile(path, GENERIC_RW, 0, IntPtr.Zero, 2, NOBUF_WT, IntPtr.Zero)) {
      if (h.IsInvalid) return "open failed " + Marshal.GetLastWin32Error();
      uint done; var sw = Stopwatch.StartNew();
      for (long o = 0; o < total; o += blk) WriteFile(h, buf, (uint)blk, out done, IntPtr.Zero);
      double w = total / sw.Elapsed.TotalSeconds / 1e6;
      long np; SetFilePointerEx(h, 0, out np, 0); sw.Restart();
      for (long o = 0; o < total; o += blk) ReadFile(h, buf, (uint)blk, out done, IntPtr.Zero);
      double r = total / sw.Elapsed.TotalSeconds / 1e6;
      // random 4K reads
      int q = 4096; var rnd = new Random(4); int ops = 20000; sw.Restart();
      for (int i = 0; i < ops; i++) { SetFilePointerEx(h, (long)(rnd.Next((int)(total / q))) * q, out np, 0); ReadFile(h, buf, (uint)q, out done, IntPtr.Zero); }
      double iops = ops / sw.Elapsed.TotalSeconds;
      res = string.Format("seq write {0:F0} MB/s, seq read {1:F0} MB/s, 4K random read {2:F0} IOPS (queue depth 1)", w, r, iops);
    }
    Marshal.FreeHGlobal(raw); File.Delete(path); return res;
  }
}
'@
"cpu SHA-256 1 thread : {0:F0} MB/s" -f [Pi5Bench]::Sha(1, 256)
"cpu SHA-256 4 threads: {0:F0} MB/s" -f [Pi5Bench]::Sha(4, 256)
"memory copy          : {0:F2} GB/s" -f [Pi5Bench]::Mem()
"disk                 : " + [Pi5Bench]::Disk("$env:TEMP\pi5bench.tmp")
