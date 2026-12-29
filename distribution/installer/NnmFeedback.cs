using System;
using System.Collections.Generic;
using System.Linq;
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