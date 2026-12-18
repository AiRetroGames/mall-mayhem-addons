// Starts Dead Rising through DeadRisingEx with no window, for DR Creator's Play page.
// Built as bin\DeadRisingLauncher.exe: DeadRisingEx.dll only skips its in-game setup when the program loading it
// is named DeadRisingLauncher, so this helper has to carry that name. Usage: DeadRisingLauncher.exe "<game folder>"
// Build: csc /nologo /platform:x64 /target:winexe /out:DeadRisingLauncher.exe DrexStart.cs
using System;
using System.IO;
using System.Runtime.InteropServices;

static class DrexStart
{
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr LoadLibraryW(string path);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Ansi)]
    static extern IntPtr GetProcAddress(IntPtr mod, string name);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    delegate bool LaunchFn([MarshalAs(UnmanagedType.LPStr)] string gameDir);

    static int Main(string[] args)
    {
        string root = args.Length > 0 ? args[0].TrimEnd('\\', '/') : "";
        string log = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "last_start.txt");
        try
        {
            string dll = Path.Combine(root, "DeadRisingEx.dll");
            if (!File.Exists(dll)) { File.WriteAllText(log, "DeadRisingEx.dll is not in the game folder"); return 2; }
            Environment.SetEnvironmentVariable("SteamAppId", "427190");
            Directory.SetCurrentDirectory(root);
            IntPtr mod = LoadLibraryW(dll);
            if (mod == IntPtr.Zero) { File.WriteAllText(log, "Could not load DeadRisingEx.dll (Windows error " + Marshal.GetLastWin32Error() + ")"); return 3; }
            IntPtr fn = GetProcAddress(mod, "LaunchDeadRisingEx");
            if (fn == IntPtr.Zero) { File.WriteAllText(log, "This DeadRisingEx.dll has no start function"); return 4; }
            LaunchFn launch = (LaunchFn)Marshal.GetDelegateForFunctionPointer(fn, typeof(LaunchFn));
            bool ok = launch(root);
            File.WriteAllText(log, ok ? "started" : "DeadRisingEx could not start the game (Windows error " + Marshal.GetLastWin32Error() + ")");
            return ok ? 0 : 1;
        }
        catch (Exception e)
        {
            try { File.WriteAllText(log, "DeadRisingEx could not start the game: " + e.Message); } catch { }
            return 5;
        }
    }
}
