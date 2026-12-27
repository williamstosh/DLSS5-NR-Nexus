using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using NexusSetup;
[assembly: AssemblyTitle("NR Nexus Manager")]
[assembly: AssemblyProduct("NR Nexus Manager")]
namespace NexusSetup
{
    internal static class UpdateFixture
    {
        [STAThread]
        private static void Main(string[] args)
        {
            if (NnmSelfUpdate.TryHandle(ref args)) return;
            if (args.Length < 2) return;
            string result = args[1];
            try
            {
                if (args[0] == "update")
                {
                    NnmSelfUpdate.StageAndStart(Process.GetCurrentProcess().MainModule.FileName,
                        args[2], args[3], args[4], new[] { "result", result, "space test", "quote\" test", "", @"trail\" });
                    return;
                }
                if (args[0] == "result")
                {
                    var version = FileVersionInfo.GetVersionInfo(Process.GetCurrentProcess().MainModule.FileName);
                    File.WriteAllLines(result, new[] { version.ProductVersion, NnmSelfUpdate.LastUpdateError ?? "", args.Length.ToString() }.Concat(args.Skip(2)));
                }
            }
            catch (Exception error) { File.WriteAllLines(result, new[] { "Error", error.Message }); }
        }
    }
}
