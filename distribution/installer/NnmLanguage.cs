using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text.RegularExpressions;

namespace NexusSetup
{
    public sealed class NnmLanguage
    {
        public static readonly string[] Codes={"en","de","fr","es","it","pt-BR","ru","bg","sl","tr","th","ja","ko","zh-Hans","zh-Hant"};
        public static readonly string[] Names={"English","Deutsch","Français","Español","Italiano","Português (Brasil)","Русский","Български","Slovenščina","Türkçe","ไทย","日本語","한국어","简体中文","繁體中文"};
        readonly Dictionary<string,string[]> values=new Dictionary<string,string[]>(StringComparer.Ordinal);
        readonly Dictionary<string,string> shared=new Dictionary<string,string>(StringComparer.Ordinal);
        public string Code {get;private set;}
        public NnmLanguage(string code)
        {
            using(var s=Assembly.GetExecutingAssembly().GetManifestResourceStream("NNM.Strings"))
            using(var reader=new StreamReader(s)) {
                if(reader.ReadLine()!=String.Join("|",Codes))throw new InvalidDataException("Manager language IDs differ from supported languages.");
                string line;
                while((line=reader.ReadLine())!=null) {
                    if(String.IsNullOrWhiteSpace(line))continue;
                    var fields=line.Split('|');
                    if(fields.Length!=Codes.Length||fields.Any(String.IsNullOrWhiteSpace)||values.ContainsKey(fields[0]))
                        throw new InvalidDataException("Invalid Manager language row.");
                    values.Add(fields[0],fields);
                }
            }
            Set(code);
        }
        public static string SystemCode()
        {
            var n=CultureInfo.CurrentUICulture.Name;
            if(n.StartsWith("zh",StringComparison.OrdinalIgnoreCase))
                return n.Contains("Hant")||n.EndsWith("TW")||n.EndsWith("HK")||n.EndsWith("MO")?"zh-Hant":"zh-Hans";
            if(n.StartsWith("pt"))return "pt-BR";
            string basic=n.Split('-')[0];
            return Codes.Contains(basic)?basic:"en";
        }
        public void Set(string code)
        {
            Code=Codes.Contains(code)?code:SystemCode();shared.Clear();
            if(Code=="en")return;
            using(var stream=Assembly.GetExecutingAssembly().GetManifestResourceStream("NNM.Lang."+Code))
                if(stream!=null) using(var reader=new StreamReader(stream)) {
                    string source=reader.ReadToEnd();
                    foreach(Match match in Regex.Matches(source,"\\{\\s*\"((?:\\\\.|[^\"\\\\])*)\"\\s*,\\s*\"((?:\\\\.|[^\"\\\\])*)\"\\s*\\}",RegexOptions.CultureInvariant)) {
                        string en=Unescape(match.Groups[1].Value),local=Unescape(match.Groups[2].Value);
                        shared[en]=local;
                    }
                }
        }
        static string Unescape(string s){return s.Replace("\\n","\n").Replace("\\r","\r").Replace("\\t","\t").Replace("\\\"","\"").Replace("\\\\","\\");}
        public string T(string key)
        {
            string[] row;string v;
            if(key==null)return "";
            if(values.TryGetValue(key,out row))return row[Array.IndexOf(Codes,Code)];
            return shared.TryGetValue(key,out v)?v:key;
        }
        public int Count {get{return values.Count;}}
    }
}