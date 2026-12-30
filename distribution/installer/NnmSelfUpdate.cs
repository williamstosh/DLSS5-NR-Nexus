using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

namespace NexusSetup
{
    // One-shot portable executable replacement. No installer, shell, service, or
    // operating-system configuration changes; all transaction files share the target volume.
    internal static class NnmSelfUpdate
    {
        private const string HelperFlag = "--nnm-self-update";
        private const string CleanupFlag = "--nnm-update-cleanup";
        private const string Prefix = ".nnm-update-";
        private const string Product = "NR Nexus Manager";
        private const string ReceiptName = "transaction.json";
        private const string HelperName = "helper.exe";
        private const string StageName = "new.exe";
        private const string BackupName = "old.exe";
        internal static string LastUpdateError { get; private set; }

        private sealed class Transaction
        {
            public string Token { get; set; }
            public string Target { get; set; }
            public string OldSha { get; set; }
            public string NewSha { get; set; }
            public string Version { get; set; }
            public int ParentPid { get; set; }
            public long ParentStart { get; set; }
            public int HelperPid { get; set; }
            public long HelperStart { get; set; }
            public string[] Args { get; set; }
            public string State { get; set; }
            public string Error { get; set; }
        }

        private static bool Same(string a, string b) { return String.Equals(a, b, StringComparison.OrdinalIgnoreCase); }
        private static bool Digest(string s) { return s != null && s.Length == 64 && s.All(Uri.IsHexDigit); }
        private static string Hash(string path)
        {
            using (var stream = File.OpenRead(path))
            using (var sha = SHA256.Create())
                return BitConverter.ToString(sha.ComputeHash(stream)).Replace("-", "");
        }
        private static string Full(string path)
        {
            string full = Path.GetFullPath(path);
            if (full.StartsWith(@"\\", StringComparison.Ordinal) || full.Substring(2).Contains(":"))
                throw new IOException("The update requires a local absolute path.");
            for (string probe = full; !String.IsNullOrEmpty(probe); probe = Path.GetDirectoryName(probe))
            {
                if ((File.Exists(probe) || Directory.Exists(probe)) &&
                    (File.GetAttributes(probe) & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("An update path contains a reparse point.");
            }
            return full;
        }
        private static void ValidateExe(string path, string expectedVersion, string expectedSha)
        {
            if (!Digest(expectedSha) || !Same(Hash(path), expectedSha))
                throw new InvalidDataException("The executable digest differs from the verified update.");
            using (var stream = File.OpenRead(path))
            using (var reader = new BinaryReader(stream))
            {
                if (stream.Length < 128 || reader.ReadUInt16() != 0x5a4d) throw new InvalidDataException("Invalid Windows executable.");
                stream.Position = 60;
                long pe = reader.ReadInt32();
                if (pe < 64 || pe > stream.Length - 94) throw new InvalidDataException("Invalid PE header.");
                stream.Position = pe;
                if (reader.ReadUInt32() != 0x4550 || reader.ReadUInt16() != 0x8664)
                    throw new InvalidDataException("The Manager must be a Windows x64 executable.");
                stream.Position = pe + 24;
                if (reader.ReadUInt16() != 0x20b) throw new InvalidDataException("The Manager must be a PE32+ executable.");
                stream.Position = pe + 92;
                if (reader.ReadUInt16() != 2) throw new InvalidDataException("The Manager must be a Windows GUI executable.");
            }
            var version = FileVersionInfo.GetVersionInfo(path);
            if (version.ProductName != Product || String.IsNullOrWhiteSpace(version.ProductVersion) ||
                (expectedVersion != null && version.ProductVersion != expectedVersion))
                throw new InvalidDataException("The executable product or version differs from the Manager release.");
        }
        // Windows command-line quoting preserves quotes, empty arguments, and trailing backslashes.
        private static string Quote(string arg)
        {
            if (arg == null || arg.IndexOf('\0') >= 0) throw new ArgumentException("Invalid update argument.");
            var result = new StringBuilder("\""); int slashes = 0;
            foreach (char ch in arg)
            {
                if (ch == '\\') { slashes++; continue; }
                if (ch == '"') { result.Append('\\', slashes * 2 + 1).Append(ch); slashes = 0; continue; }
                result.Append('\\', slashes).Append(ch); slashes = 0;
            }
            return result.Append('\\', slashes * 2).Append('"').ToString();
        }
        private static Process Start(string exe, string[] args, string directory)
        {
            var start = new ProcessStartInfo(exe, String.Join(" ", args.Select(Quote))) {
                WorkingDirectory = directory, UseShellExecute = false
            };
            var process = Process.Start(start);
            if (process == null) throw new IOException("Windows did not start the Manager process.");
            return process;
        }
        private static string EventName(string token, string kind) { return @"Local\NRNexusManagerUpdate-" + token + "-" + kind; }
        private static void Save(string folder, Transaction tx)
        {
            string receipt = Path.Combine(folder, ReceiptName), temp = receipt + ".new";
            File.WriteAllText(temp, new JavaScriptSerializer().Serialize(tx), new UTF8Encoding(false));
            if (File.Exists(receipt)) File.Replace(temp, receipt, null);
            else File.Move(temp, receipt);
        }
        private static Transaction Read(string folder)
        {
            return new JavaScriptSerializer().Deserialize<Transaction>(File.ReadAllText(Path.Combine(folder, ReceiptName)));
        }
        private static string VerifyFolder(string folder, Transaction tx)
        {
            folder = Full(folder);
            Guid id;
            if (tx == null || !Guid.TryParseExact(tx.Token, "N", out id) ||
                Path.GetFileName(folder) != Prefix + tx.Token || !Digest(tx.OldSha) || !Digest(tx.NewSha) ||
                tx.Args == null || tx.ParentPid <= 0 || String.IsNullOrWhiteSpace(tx.Version))
                throw new InvalidDataException("Invalid Manager update transaction.");
            string target = Full(tx.Target);
            if (!Same(Path.GetDirectoryName(target), Path.GetDirectoryName(folder)) ||
                !Path.GetExtension(target).Equals(".exe", StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("The update transaction is not adjacent to its Manager.");
            foreach (string file in new[] { ReceiptName, HelperName, StageName, BackupName, ReceiptName + ".new" })
                Full(Path.Combine(folder, file));
            return target;
        }
        private static void Clean(string folder)
        {
            // Never recursively remove unknown files or arbitrary directories.
            foreach (string name in new[] { StageName, BackupName, ReceiptName + ".new", HelperName, ReceiptName })
            {
                string path = Full(Path.Combine(folder, name));
                if (File.Exists(path)) File.Delete(path);
            }
            if (Directory.Exists(folder) && !Directory.EnumerateFileSystemEntries(folder).Any()) Directory.Delete(folder);
        }

        internal static void StageAndStart(string currentExe, string verifiedNewExe, string expectedSha256, string expectedVersion, string[] restartArgs)
        {
            string target = Full(currentExe), source = Full(verifiedNewExe);
            using (var parent = Process.GetCurrentProcess())
            {
                if (!Same(target, Full(parent.MainModule.FileName)) || Same(target, source))
                    throw new InvalidOperationException("Update only the running Manager using a separate verified executable.");
                string oldSha = Hash(target);
                ValidateExe(target, null, oldSha);
                ValidateExe(source, expectedVersion, expectedSha256);
                if (String.IsNullOrWhiteSpace(expectedVersion) || Same(oldSha, expectedSha256))
                    throw new InvalidOperationException("The verified update is identical to the running Manager.");
                string token = Guid.NewGuid().ToString("N");
                string folder = Full(Path.Combine(Path.GetDirectoryName(target), Prefix + token));
                Directory.CreateDirectory(folder);
                Process helper = null;
                try
                {
                    var tx = new Transaction {
                        Token = token, Target = target, OldSha = oldSha, NewSha = expectedSha256,
                        Version = expectedVersion, ParentPid = parent.Id, ParentStart = parent.StartTime.ToUniversalTime().Ticks,
                        Args = (restartArgs ?? new string[0]).ToArray(), State = "Prepared", Error = ""
                    };
                    foreach (string arg in tx.Args) Quote(arg);
                    File.Copy(source, Path.Combine(folder, StageName));
                    File.Copy(target, Path.Combine(folder, HelperName));
                    ValidateExe(Path.Combine(folder, StageName), expectedVersion, expectedSha256);
                    ValidateExe(Path.Combine(folder, HelperName), null, oldSha);
                    Save(folder, tx);
                    bool createdReady, createdProceed;
                    using (var ready = new EventWaitHandle(false, EventResetMode.AutoReset, EventName(token, "ready"), out createdReady))
                    using (var proceed = new EventWaitHandle(false, EventResetMode.AutoReset, EventName(token, "proceed"), out createdProceed))
                    {
                        if (!createdReady || !createdProceed) throw new IOException("Manager update handshake already exists.");
                        helper = Start(Path.Combine(folder, HelperName), new[] { HelperFlag, folder }, folder);
                        if (!ready.WaitOne(TimeSpan.FromSeconds(15)) || helper.HasExited)
                            throw new IOException("The Manager update helper could not verify the running process.");
                        proceed.Set();
                    }
                }
                catch
                {
                    // No proceed signal means the helper cannot replace the target.
                    if (helper == null || helper.HasExited || helper.WaitForExit(2000)) Clean(folder);
                    throw;
                }
                finally { if (helper != null) helper.Dispose(); }
            }
        }

        private static void Helper(string folder)
        {
            Transaction tx = Read(folder);
            string target = VerifyFolder(folder, tx), stage = Path.Combine(folder, StageName),
                backup = Path.Combine(folder, BackupName), helper = Path.Combine(folder, HelperName);
            bool parentExited = false;
            using (var self = Process.GetCurrentProcess())
            {
                if (!Same(Full(self.MainModule.FileName), helper)) throw new InvalidDataException("Unexpected updater executable.");
                ValidateExe(helper, null, tx.OldSha);
                ValidateExe(stage, tx.Version, tx.NewSha);
                using (var parent = Process.GetProcessById(tx.ParentPid))
                {
                    if (parent.Id == self.Id || parent.HasExited || parent.StartTime.ToUniversalTime().Ticks != tx.ParentStart ||
                        !Same(Full(parent.MainModule.FileName), target)) throw new InvalidDataException("The running Manager identity changed.");
                    ValidateExe(target, null, tx.OldSha);
                    using (var ready = EventWaitHandle.OpenExisting(EventName(tx.Token, "ready")))
                    using (var proceed = EventWaitHandle.OpenExisting(EventName(tx.Token, "proceed")))
                    {
                        ready.Set();
                        if (!proceed.WaitOne(TimeSpan.FromSeconds(15))) return;
                    }

                    tx.HelperPid = self.Id; tx.HelperStart = self.StartTime.ToUniversalTime().Ticks;
                    try
                    {
                        if (!parent.WaitForExit(45000)) throw new IOException("The Manager did not exit in time. No executable was replaced.");
                        parentExited = true;
                        ValidateExe(target, null, tx.OldSha);
                        ValidateExe(stage, tx.Version, tx.NewSha);
                        if (File.Exists(backup)) throw new IOException("The update backup already exists.");
                        File.Replace(stage, target, backup);
                        ValidateExe(backup, null, tx.OldSha);
                        ValidateExe(target, tx.Version, tx.NewSha);
                        tx.State = "Updated";
                        Save(folder, tx);
                        using (Start(target, tx.Args.Concat(new[] { CleanupFlag, folder }).ToArray(), Path.GetDirectoryName(target))) { }
                    }
                    catch (Exception error)
                    {
                        tx.Error = error.Message;
                        tx.State = "Failed";
                        try
                        {
                            // Restore only when the two files are exactly the verified
                            // transaction bytes. Never overwrite a third-party change.
                            if (File.Exists(backup) && Same(Hash(backup), tx.OldSha))
                            {
                                if (!File.Exists(target)) File.Move(backup, target);
                                else if (Same(Hash(target), tx.NewSha)) File.Replace(backup, target, null);
                            }
                            if (File.Exists(target) && Same(Hash(target), tx.OldSha))
                            {
                                Save(folder, tx);
                                if (parentExited)
                                    using (Start(target, tx.Args.Concat(new[] { CleanupFlag, folder }).ToArray(), Path.GetDirectoryName(target))) { }
                            }
                            else
                            {
                                tx.State = "RecoveryRequired";
                                Save(folder, tx);
                            }
                        }
                        catch (Exception rollbackError)
                        {
                            tx.State = "RecoveryRequired";
                            tx.Error += " " + rollbackError.Message;
                            Save(folder, tx);
                        }
                    }
                }
            }
        }

        private static void Cleanup(string folder)
        {
            var tx = Read(folder);
            string target = VerifyFolder(folder, tx);
            using (var self = Process.GetCurrentProcess())
            {
                if (!Same(target, Full(self.MainModule.FileName))) return;
                string expected = tx.State == "Updated" ? tx.NewSha : tx.State == "Failed" ? tx.OldSha : null;
                if (expected == null || !Same(Hash(target), expected)) return;
                LastUpdateError = tx.State == "Failed" ? tx.Error : null;
                // The helper is a real process, not a script. Wait for that exact
                // process before deleting its executable; PID reuse cannot block cleanup.
                try
                {
                    using (var helper = Process.GetProcessById(tx.HelperPid))
                    {
                        if (!helper.HasExited && helper.StartTime.ToUniversalTime().Ticks == tx.HelperStart &&
                            Same(Full(helper.MainModule.FileName), Path.Combine(folder, HelperName)) &&
                            !helper.WaitForExit(10000)) return;
                    }
                }
                catch (ArgumentException) { }
                Clean(folder);
            }
        }

        internal static bool TryHandle(ref string[] args)
        {
            if (args != null && args.Length == 2 && args[0] == HelperFlag)
            {
                try { Helper(Full(args[1])); }
                catch (Exception error) { Trace.WriteLine("Manager update helper: " + error.Message); }
                return true;
            }
            if (args != null && args.Length >= 2 && args[args.Length - 2] == CleanupFlag)
            {
                string folder = args[args.Length - 1];
                args = args.Take(args.Length - 2).ToArray();
                try { Cleanup(Full(folder)); }
                catch (Exception error) { Trace.WriteLine("Manager update cleanup: " + error.Message); }
            }
            return false;
        }
    }
}
