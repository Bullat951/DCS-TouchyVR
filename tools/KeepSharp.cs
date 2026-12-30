// Finds the cockpit textures of every installed aircraft and prints the fingerprints the texture shrinker must leave alone.
// Compiled by TouchyVR.ps1 (C# 5). Reads only. Same fingerprint as layer/perf.inc and dds_hash.py: FNV-1a of the first mip level
// no larger than 64 pixels.
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Threading.Tasks;

public static class KeepSharp {
    public class Module { public string Name; public int Textures; public int Unreadable; }
    public static readonly List<Module> Modules = new List<Module>();
    public static int Files, Reused;

    static int U32(byte[] b, int at) { return BitConverter.ToInt32(b, at); }
    // bytes per 4x4 block, 0 when not block compressed (the shrinker leaves those alone anyway)
    static int Block(byte[] h, int n, out int data) {
        data = 128; string cc = Encoding.ASCII.GetString(h, 84, 4);
        if (cc == "DX10") {
            data = 148; if (n < 148) return 0; int f = U32(h, 128);
            if ((f >= 70 && f <= 72) || (f >= 79 && f <= 81)) return 8;
            return (f >= 73 && f <= 78) || (f >= 82 && f <= 84) || (f >= 94 && f <= 99) ? 16 : 0;
        }
        if (cc == "DXT1" || cc == "ATI1" || cc == "BC4U" || cc == "BC4S") return 8;
        return cc == "DXT2" || cc == "DXT3" || cc == "DXT4" || cc == "DXT5" || cc == "ATI2" || cc == "BC5U" || cc == "BC5S" ? 16 : 0;
    }
    static int Fill(Stream s, byte[] b, int n) { int at = 0, k; while (at < n && (k = s.Read(b, at, n - at)) > 0) at += k; return at; }
    static void Skip(Stream s, long n) {
        if (s.CanSeek) { s.Seek(n, SeekOrigin.Current); return; }
        byte[] b = new byte[1 << 16]; int k; while (n > 0 && (k = s.Read(b, 0, (int)Math.Min(n, b.Length))) > 0) n -= k;
    }
    // 0: not one the shrinker would touch. Throws when the file is not a readable DDS.
    static ulong Print(Stream s) {
        byte[] h = new byte[148]; int n = Fill(s, h, 148);
        if (n < 128 || h[0] != 'D' || h[1] != 'D' || h[2] != 'S' || h[3] != ' ') throw new InvalidDataException();
        int height = U32(h, 12), width = U32(h, 16), mips = Math.Max(1, U32(h, 28)), data, block = Block(h, n, out data);
        if (block == 0 || Math.Max(width, height) < 2048) return 0;
        long at = data;
        for (int m = 0; m < mips; m++) {
            int w = Math.Max(1, width >> m), t = Math.Max(1, height >> m); int size = 0; long full = (long)((w + 3) / 4) * ((t + 3) / 4) * block;
            if (Math.Max(w, t) > 64) { at += full; continue; }
            size = (int)full; byte[] b = new byte[size]; int have = 0;
            if (at < n) return 0;
            Skip(s, at - n); have = Fill(s, b, size); if (have < size) throw new InvalidDataException();
            ulong f = 14695981039346656037UL; foreach (byte x in b) f = unchecked((f ^ x) * 1099511628211UL); return f;
        }
        return 0;                                          // without small mip levels: not complete, never halved
    }
    static bool Has(string s, string part) { return s.IndexOf(part, StringComparison.OrdinalIgnoreCase) >= 0; }
    // own: DCS's modules keep the cockpit in Mods and the outside in CoreMods, so their Textures folder is cockpit too.
    // An aircraft added to Saved Games has both in one folder: there only what is named cockpit counts.
    // In Liveries every aircraft skin is a folder too; the cockpit ones are named so (Cockpit_F-16C, JF-17-CPT, A-10C-2020-CPT).
    static bool Wanted(string rel, bool own) {
        if (!rel.EndsWith(".dds", StringComparison.OrdinalIgnoreCase) && !rel.EndsWith(".zip", StringComparison.OrdinalIgnoreCase)) return false;
        return Has(rel, "cockpit") || (own && rel.StartsWith("Textures\\", StringComparison.OrdinalIgnoreCase));
    }
    class Job { public string Path, Key; public int Module; public List<string> Prints = new List<string>(); public int Bad; public bool Cached; }

    // cache: "file|size|time|unreadable|print,print..." per line, so that the next run reads only what an update changed
    public static string[] Scan(string[] own, string[] added, string liveries, string cache) {
        Modules.Clear(); Files = Reused = 0;
        Dictionary<string, string[]> old = new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase);
        if (File.Exists(cache)) foreach (string l in File.ReadAllLines(cache)) { string[] p = l.Split('|'); if (p.Length == 5) old[p[0] + "|" + p[1] + "|" + p[2]] = p; }
        List<Job> jobs = new List<Job>();
        foreach (string root in own.Concat(added).Concat(new[] { liveries })) {
            if (!Directory.Exists(root)) continue;
            foreach (string dir in Directory.GetDirectories(root)) {
                bool skins = root == liveries; if (skins && !Has(Path.GetFileName(dir), "cockpit") && !Has(Path.GetFileName(dir), "cpt")) continue;
                string[] all; try { all = Directory.GetFiles(dir, "*", SearchOption.AllDirectories); } catch (Exception) { continue; }
                int at = Modules.Count; bool any = false;
                foreach (string f in all) {
                    string rel = f.Substring(dir.Length + 1); if (!Wanted(skins ? "cockpit\\" + rel : rel, own.Contains(root))) continue;
                    FileInfo i = new FileInfo(f); any = true;
                    Job j = new Job { Path = f, Module = at, Key = f + "|" + i.Length + "|" + i.LastWriteTimeUtc.Ticks }; string[] p;
                    if (old.TryGetValue(j.Key, out p)) { j.Cached = true; j.Bad = int.Parse(p[3]); if (p[4] != "") j.Prints.AddRange(p[4].Split(',')); }
                    jobs.Add(j);
                }
                if (any) Modules.Add(new Module { Name = Path.GetFileName(dir) + (skins ? " (livery)" : "") });
            }
        }
        ParallelOptions o = new ParallelOptions { MaxDegreeOfParallelism = Math.Max(1, Math.Min(8, Environment.ProcessorCount - 2)) };
        List<Action> work = new List<Action>();
        foreach (Job job in jobs.Where(x => !x.Cached)) {
            Job j = job;
            if (!j.Path.EndsWith(".zip", StringComparison.OrdinalIgnoreCase)) {
                work.Add(() => One(j, () => new FileStream(j.Path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 4096), null)); continue;
            }
            List<string> names = new List<string>();
            try { using (ZipArchive z = ZipFile.OpenRead(j.Path)) foreach (ZipArchiveEntry e in z.Entries) if (e.Length > 1 << 16 && e.FullName.EndsWith(".dds", StringComparison.OrdinalIgnoreCase)) names.Add(e.FullName); }
            catch (Exception) { j.Bad++; }
            const int parts = 16;                          // one archive can be most of the work: share it out
            for (int k = 0; k < parts; k++) {
                List<string> mine = names.Where((x, i) => i % parts == k).ToList(); if (mine.Count == 0) continue;
                work.Add(() => { using (ZipArchive z = ZipFile.OpenRead(j.Path)) foreach (string n in mine) { ZipArchiveEntry e = z.GetEntry(n); One(j, () => e.Open(), n); } });
            }
        }
        Parallel.ForEach(System.Collections.Concurrent.Partitioner.Create(work, true), o, a => a());
        HashSet<string> prints = new HashSet<string>(); List<string> lines = new List<string>();
        foreach (Job j in jobs) {
            Files++; if (j.Cached) Reused++;
            Modules[j.Module].Textures += j.Prints.Count; Modules[j.Module].Unreadable += j.Bad; j.Prints.Sort();
            foreach (string p in j.Prints) prints.Add(p);
            lines.Add(j.Key + "|" + j.Bad + "|" + string.Join(",", j.Prints));
        }
        File.WriteAllLines(cache, lines);
        return prints.OrderBy(x => x).ToArray();
    }
    static void One(Job j, Func<Stream> open, string name) {
        ulong f = 0; bool bad = false;
        try { using (Stream s = open()) f = Print(s); } catch (Exception) { bad = true; }
        lock (j) { if (bad) j.Bad++; else if (f != 0) j.Prints.Add(f.ToString("x16")); }
    }
}
