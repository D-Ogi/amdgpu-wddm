// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Issue #62. Run one window per process so WPF and the driver read fresh settings.
using System;
using System.Diagnostics;
using System.Management;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Interop;
using System.Windows.Media;
using Drawing = System.Drawing;

internal static class WpfWindow
{
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr GetModuleHandle(string name);

    [DllImport("user32.dll")]
    private static extern IntPtr WindowFromPoint(Drawing.Point point);

    private static readonly Color[] Colours = {
        Colors.Crimson, Colors.LimeGreen, Colors.DodgerBlue, Colors.Gold
    };

    private static bool CheckRoute(HwndTarget target, bool software)
    {
        int tier = RenderCapability.Tier >> 16;
        bool on12 = GetModuleHandle("d3d9on12.dll") != IntPtr.Zero;
        string shell = IntPtr.Size == 4 ? "amdgpu_wddm_d3d1232.dll" : "amdgpu_wddm_d3d12.dll";
        if (GetModuleHandle(shell) == IntPtr.Zero)
            shell = GetModuleHandle("amdgpu_wddm_d3d12.dll") != IntPtr.Zero ? "amdgpu_wddm_d3d12.dll" : "none";
        Console.WriteLine("bits={0} process={1} target={2} tier={3} on12={4} shell={5}",
            IntPtr.Size * 8, RenderOptions.ProcessRenderMode, target.RenderMode, tier, on12, shell);
        if (software) return RenderOptions.ProcessRenderMode == RenderMode.SoftwareOnly;
        return RenderOptions.ProcessRenderMode == RenderMode.Default && target.RenderMode == RenderMode.Default &&
            tier > 0 && on12 && shell != "none";
    }

    // Loaded modules and a hardware-capable tier alone can survive a fallback.
    // Measure this PID only. Allow the provider to publish the latest sample.
    private static async Task<ulong> GpuTime()
    {
        await Task.Delay(1200);
        string prefix = "pid_" + Process.GetCurrentProcess().Id + "_";
        ulong time = 0;
        using (var query = new ManagementObjectSearcher(
            "SELECT Name, RunningTime FROM Win32_PerfRawData_GPUPerformanceCounters_GPUEngine"))
        using (var engines = query.Get())
        {
            foreach (ManagementObject engine in engines)
            {
                using (engine)
                {
                    string name = engine["Name"] as string;
                    if (name != null && name.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                        time += Convert.ToUInt64(engine["RunningTime"]);
                }
            }
        }
        Console.WriteLine("gpu_ticks={0}", time);
        if (time == 0) throw new InvalidOperationException("No GPU running time for the WPF process.");
        return time;
    }

    private enum Picture { Match, White, Wrong }

    // Four samples per quadrant. Ignore antialiased boundaries and the window corners.
    private static Picture Inspect(Drawing.Bitmap image, int frame)
    {
        bool match = true, white = true;
        for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
        {
            Color want = Colours[(frame + x / 2 + 2 * (y / 2)) % 4];
            Drawing.Color got = image.GetPixel((2 * x + 1) * image.Width / 8, (2 * y + 1) * image.Height / 8);
            match &= Math.Abs(got.R - want.R) <= 5 && Math.Abs(got.G - want.G) <= 5 && Math.Abs(got.B - want.B) <= 5;
            white &= got.R == 255 && got.G == 255 && got.B == 255;
        }
        return match ? Picture.Match : white ? Picture.White : Picture.Wrong;
    }

    // Sample the composed desktop. A render-target readback misses a blank Present.
    private static async Task<Picture> Observe(Window window, IntPtr hwnd, int frame, int width, int height)
    {
        int consecutive = 0;
        Picture last = Picture.Wrong;
        using (var image = new Drawing.Bitmap(width, height))
        using (var graphics = Drawing.Graphics.FromImage(image))
        {
            for (int attempt = 0; attempt < 40; ++attempt)
            {
                await Task.Delay(100);
                Point origin = window.PointToScreen(new Point());
                Point end = window.PointToScreen(new Point(window.ActualWidth, window.ActualHeight));
                int left = (int)Math.Round(origin.X), top = (int)Math.Round(origin.Y);
                if (Math.Round(end.X - origin.X) != width || Math.Round(end.Y - origin.Y) != height ||
                    WindowFromPoint(new Drawing.Point(left + width / 2, top + height / 2)) != hwnd)
                {
                    consecutive = 0;
                    continue;
                }
                graphics.CopyFromScreen(left, top, 0, 0, image.Size);
                Picture current = Inspect(image, frame);
                consecutive = current == last ? consecutive + 1 : 1;
                last = current;
                if (current == Picture.Match && consecutive >= 2) return current;
            }
        }
        return last == Picture.White && consecutive >= 10 ? Picture.White : Picture.Wrong;
    }

    private static async Task<int> Test(Window window, bool software)
    {
        IntPtr hwnd = new WindowInteropHelper(window).Handle;
        HwndTarget target = HwndSource.FromHwnd(hwnd).CompositionTarget;
        for (int frame = 0; frame < 3; ++frame)
        {
            // Bracket the repaint itself. Neither desktop capture nor device startup counts.
            ulong before = !software && frame == 1 ? await GpuTime() : 0;
            int width = frame == 2 ? 512 : 384, height = frame == 2 ? 337 : 261;
            Vector size = target.TransformFromDevice.Transform(new Vector(width, height));
            window.Width = size.X;
            window.Height = size.Y;
            var grid = new UniformGrid { Rows = 2, Columns = 2 };
            for (int i = 0; i < 4; ++i)
                grid.Children.Add(new Border { Background = new SolidColorBrush(Colours[(frame + i) % 4]) });
            window.Content = grid;
            if (before != 0 && await GpuTime() <= before)
            {
                Console.Error.WriteLine("No GPU work observed during the repaint.");
                return 2;
            }
            Picture result = await Observe(window, hwnd, frame, width, height);
            Console.WriteLine("frame={0} size={1}x{2} picture={3}", frame, width, height, result);
            if (!CheckRoute(target, software)) return 2;
            if (!software && frame == 0 && result == Picture.White) return 3;
            if (result != Picture.Match) return 4;
        }
        return 0;
    }

    [STAThread]
    private static int Main(string[] args)
    {
        if (args.Length != 1 || (args[0] != "gpu" && args[0] != "software")) return 1;
        bool software = args[0] == "software";
        if (software) RenderOptions.ProcessRenderMode = RenderMode.SoftwareOnly;
        var application = new Application { ShutdownMode = ShutdownMode.OnExplicitShutdown };
        var window = new Window {
            Title = "WPF #62", WindowStyle = WindowStyle.None, ResizeMode = ResizeMode.NoResize,
            Left = 64, Top = 64, Width = 384, Height = 261, Topmost = true
        };
        window.Loaded += async delegate {
            int result = 2;
            try { result = await Test(window, software); }
            catch (Exception ex) { Console.Error.WriteLine(ex.Message); }
            application.Shutdown(result);
        };
        return application.Run(window);
    }
}
