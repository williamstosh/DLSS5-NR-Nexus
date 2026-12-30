using System;
using System.Collections.Generic;
using System.Linq;
using System.IO;
using System.IO.Compression;
using System.Text;
using System.Text.RegularExpressions;

namespace NexusSetup
{
    // Manager reports contain only explicit player-reviewed fields. As with
    // report_bundle.hpp, apply redaction at every output boundary.
    public static class NnmFeedback
    {
        public const string IssueUrl="https://github.com/williamstosh/DLSS5-NR-Nexus/issues/new/choose";
        public const string WikiUrl="https://github.com/williamstosh/DLSS5-NR-Nexus/wiki";
        public const string DiscordUrl="https://discord.com/channels/1408098019194310818/1571133175827271833";
        public sealed class Attachment
        {
            public string Name {get;internal set;}
            public string Content {get;internal set;}
        }
        // Only named, relevant files from the selected installation. No recursive collection.
        public static List<Attachment> Collect(string exe,string nativeIni,string sourceIni,string carrierIni)
        {
            var result=new List<Attachment>();
            var seen=new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            Action<string,string> add=(name,path)=>{
                if(String.IsNullOrWhiteSpace(path))return;
                try {
                    path=Path.GetFullPath(path);
                    if(!seen.Add(path)||!File.Exists(path))return;
                    // Keep the preview finite; a long log is represented by its most recent tail.
                    string content;
                    using(var f=new FileStream(path,FileMode.Open,FileAccess.Read,FileShare.ReadWrite|FileShare.Delete)){
                        const int max=512*1024;
                        bool tail=f.Length>max;
                        if(tail)f.Seek(-max,SeekOrigin.End);
                        using(var r=new StreamReader(f,Encoding.UTF8,true))content=(tail?"[Recent log excerpt]\r\n":"")+r.ReadToEnd();
                    }
                    result.Add(new Attachment{Name=name,Content=Redact(content)});
                } catch(IOException){} catch(UnauthorizedAccessException){} catch(ArgumentException){}
            };
            Action<string,string> owner=(prefix,ini)=>{
                if(String.IsNullOrWhiteSpace(ini))return;
                add(prefix+"-config.ini",ini);
                add(prefix+"-ReShade.log",Path.Combine(Path.GetDirectoryName(Path.GetFullPath(ini)),"ReShade.log"));
            };
            owner("native",nativeIni);owner("source",sourceIni);owner("carrier",carrierIni);
            if(!String.IsNullOrWhiteSpace(exe))add("game-ReShade.log",Path.Combine(Path.GetDirectoryName(Path.GetFullPath(exe)),"ReShade.log"));
            return result;
        }
        public static void SaveZip(string path,string report,IEnumerable<Attachment> attachments)
        {
            using(var f=new FileStream(path,FileMode.Create,FileAccess.Write,FileShare.None))
            using(var archive=new ZipArchive(f,ZipArchiveMode.Create)){
                Action<string,string> add=(n,t)=>{using(var w=new StreamWriter(archive.CreateEntry(n).Open(),new UTF8Encoding(false)))w.Write(Redact(t));};
                add("report.txt",report);
                foreach(var a in attachments??Enumerable.Empty<Attachment>())add(a.Name,a.Content);
            }
        }
        static readonly string[] Fields={"Category","Game","Manager version","Add-on version","Original API","Effective API","Architecture","Route","Host","Converter","Step","Error","Reproduction"};
        public static string Redact(string source)
        {
            string value=source??"";
            var profile=Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            if(!String.IsNullOrEmpty(profile))value=Regex.Replace(value,Regex.Escape(profile),"<path>",RegexOptions.IgnoreCase);
            string user=Environment.UserName;
            if(!String.IsNullOrEmpty(user)&&user.Length>2)value=Regex.Replace(value,"(?<![\\w])"+Regex.Escape(user)+"(?![\\w])","<user>",RegexOptions.IgnoreCase);
            value=Regex.Replace(value,@"(?i)\b(?:[a-z]:[\\/]|\\\\)[^\r\n<>|\x22]+","<path>");
            value=Regex.Replace(value,@"(?i)(?:https?|ftp)://[^\s<>]+","<link>");
            value=Regex.Replace(value,@"(?i)\b(?:authorization|token|password|secret|api[_ -]?key)\x22?\s*[:=]\s*(?:\x22[^\x22\r\n]*\x22|'[^'\r\n]*')","<redacted>");
            value=Regex.Replace(value,@"(?im)\bauthorization\s*[:=]\s*(?:bearer|basic)\s+[^\r\n,;]+","<redacted>");
            value=Regex.Replace(value,@"(?i)\b(?:authorization\s*[:=]\s*(?:bearer\s+)?|token\s*[:=]\s*|password\s*[:=]\s*|secret\s*[:=]\s*|api[_ -]?key\s*[:=]\s*)[^\s,;]+","<redacted>");
            value=Regex.Replace(value,@"(?i)\b(?:gh[pousr]_[A-Za-z0-9_]+|github_pat_[A-Za-z0-9_]+|[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,})\b","<redacted>");
            return value;
        }
        public static string Preview(IDictionary<string,string> values)
        {
            return String.Join("\r\n",Fields.Where(k=>values.ContainsKey(k)&&!String.IsNullOrWhiteSpace(values[k]))
                .Select(k=>k+": "+Redact(values[k])).ToArray());
        }
    }
}