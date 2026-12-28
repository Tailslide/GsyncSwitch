namespace GsyncSwitchCli
{
    static class Program
    {
        const int ExitOk = 0;
        const int ExitFailed = 1;
        const int ExitUsage = 2;

        const string Help = """
            Usage: GsyncSwitchCli <command>

              status                      Show the current settings
              enable-gsync                Turn G-Sync on, in the mode it last had
              disable-gsync
              toggle-gsync
              enable-vsync                Force V-Sync on
              disable-vsync               Force V-Sync off
              default-vsync               Let each app decide about V-Sync
              toggle-vsync                Force V-Sync off, or go back to the mode it had before
              enable-framelimiter <fps>   Limit the frame rate, from 1 to 1023
              disable-framelimiter
              toggle-framelimiter <fps>   Turn the limiter off if it is on, otherwise limit to <fps>
              enable-hdr                  Turn HDR on for every display that supports it
              disable-hdr
              toggle-hdr                  Turn HDR off if any display has it on, otherwise turn it on
              help

            Exit code: 0 if it worked, 1 if it failed, 2 if the command was not understood.
            """;

        static int Main(string[] args)
        {
            if (args.Length == 0)
                return UsageError("No command given.");

            string command = args[0].ToLowerInvariant();
            bool takesFps = command is "enable-framelimiter" or "toggle-framelimiter";
            int fps = 0;
            if (takesFps)
            {
                if (args.Length < 2)
                    return UsageError($"{command} needs a frame rate.");
                if (!int.TryParse(args[1], out fps) || fps < 1 || fps > GsyncSwitchAPI.MaxFrameLimit)
                    return UsageError($"The frame rate must be a whole number from 1 to {GsyncSwitchAPI.MaxFrameLimit}.");
            }
            if (args.Length > (takesFps ? 2 : 1))
                return UsageError($"Too many arguments for {command}.");

            try
            {
                switch (command)
                {
                    case "help" or "--help" or "-h" or "/?":
                        Console.WriteLine(Help);
                        return ExitOk;

                    case "status":
                        return ShowStatus();

                    case "enable-gsync":
                        return SwitchGsync(true);
                    case "disable-gsync":
                        return SwitchGsync(false);
                    case "toggle-gsync":
                        return SwitchGsync(GsyncSwitchAPI.GetGsync() == 0);

                    case "enable-vsync":
                        return SwitchVsync(VsyncState.On);
                    case "disable-vsync":
                        return SwitchVsync(VsyncState.Off);
                    case "default-vsync":
                        return SwitchVsync(VsyncState.AppControlled);
                    case "toggle-vsync":
                        return SwitchVsync(GsyncSwitchAPI.GetVsync() == VsyncState.Off ? VsyncState.Restore : VsyncState.Off);

                    case "enable-framelimiter":
                        return SwitchFrameLimiter(fps);
                    case "disable-framelimiter":
                        return SwitchFrameLimiter(0);
                    case "toggle-framelimiter":
                        return SwitchFrameLimiter(GsyncSwitchAPI.GetFrameLimiter() == 0 ? fps : 0);

                    case "enable-hdr":
                        return SwitchHdr(true);
                    case "disable-hdr":
                        return SwitchHdr(false);
                    case "toggle-hdr":
                        return SwitchHdr(GsyncSwitchAPI.GetHdr() == HdrState.Off);

                    default:
                        return UsageError($"Unknown command: {args[0]}");
                }
            }
            catch (DriverException e)
            {
                return Failed(e.Message);
            }
            catch (DllNotFoundException)
            {
                return Failed("GsyncSwitchNVAPI.dll could not be loaded. It must be in the same folder as GsyncSwitchCli.");
            }
            catch (BadImageFormatException)
            {
                return Failed("GsyncSwitchNVAPI.dll could not be loaded, because it is damaged or not a 64-bit DLL.");
            }
            catch (EntryPointNotFoundException)
            {
                return Failed("GsyncSwitchNVAPI.dll is from an older version. Replace it with the one that came with this GsyncSwitchCli.");
            }
        }

        static int SwitchGsync(bool on)
        {
            GsyncSwitchAPI.SetGsync(on);
            Console.WriteLine($"G-Sync: {DescribeGsync()}");
            return ExitOk;
        }

        static int SwitchVsync(VsyncState state)
        {
            GsyncSwitchAPI.SetVsync(state);
            Console.WriteLine($"V-Sync: {DescribeVsync()}");
            return ExitOk;
        }

        static int SwitchFrameLimiter(int fps)
        {
            GsyncSwitchAPI.SetFrameLimiter(fps);
            Console.WriteLine($"Frame limiter: {DescribeFrameLimiter()}");
            return ExitOk;
        }

        static int SwitchHdr(bool on)
        {
            GsyncSwitchAPI.SetHdr(on);

            // The driver sometimes accepts the change without making it, and displays take a moment to
            // switch, so wait until they have.
            HdrState wanted = on ? HdrState.On : HdrState.Off;
            HdrState actual = GsyncSwitchAPI.GetHdr();
            for (int i = 0; i < 12 && actual != wanted; i++)
            {
                Thread.Sleep(250);
                actual = GsyncSwitchAPI.GetHdr();
            }
            if (actual != wanted)
                return Failed("the driver accepted the HDR change, but it did not take effect. Windows key + Alt + B switches HDR from Windows itself.");

            Console.WriteLine($"HDR: {DescribeHdr()}");
            return ExitOk;
        }

        static int ShowStatus()
        {
            int exitCode = ExitOk;
            foreach ((string name, Func<string> describe) in new (string, Func<string>)[]
            {
                ("G-Sync", DescribeGsync),
                ("V-Sync", DescribeVsync),
                ("Frame limiter", DescribeFrameLimiter),
                ("HDR", DescribeHdr),
            })
            {
                try
                {
                    Console.WriteLine($"{name}: {describe()}");
                }
                catch (DriverException e)
                {
                    exitCode = Failed($"{name}: {e.Message}");
                }
            }
            return exitCode;
        }

        static string DescribeGsync() => GsyncSwitchAPI.GetGsync() switch
        {
            0 => "off",
            1 => "on (full screen)",
            2 => "on (full screen and windowed)",
            int mode => $"on (mode {mode})",
        };

        static string DescribeVsync() => GsyncSwitchAPI.GetVsync() switch
        {
            VsyncState.Off => "off",
            VsyncState.On => "on",
            VsyncState.AppControlled => "app decides",
            _ => "on (adaptive, fast or another special mode)",
        };

        static string DescribeFrameLimiter() => GsyncSwitchAPI.GetFrameLimiter() is int fps && fps != 0 ? $"on ({fps} FPS)" : "off";

        static string DescribeHdr()
        {
            try
            {
                return GsyncSwitchAPI.GetHdr() switch
                {
                    HdrState.Off => "off",
                    HdrState.On => "on",
                    _ => "on for some displays",
                };
            }
            catch (DriverException e) when (e.Status == GsyncSwitchAPI.NoHdrDisplay)
            {
                return "not available";
            }
        }

        static int Failed(string message)
        {
            Console.Error.WriteLine($"Error: {message}");
            return ExitFailed;
        }

        static int UsageError(string message)
        {
            Console.Error.WriteLine(message);
            Console.Error.WriteLine();
            Console.Error.WriteLine(Help);
            return ExitUsage;
        }
    }
}
