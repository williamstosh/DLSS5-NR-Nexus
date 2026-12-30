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
                    const string literal=@"""(?:\\.|[^""\\])*""";
                    foreach(Match match in Regex.Matches(source,@"\{\s*((?:"+literal+@"\s*)+),\s*((?:"+literal+@"\s*)+)\}",RegexOptions.CultureInvariant)) {
                        string en=DecodeLiterals(match.Groups[1].Value,literal),local=DecodeLiterals(match.Groups[2].Value,literal);
                        shared[en]=local;
                    }
                }
        }
        static string DecodeLiterals(string source,string literal)
        {
            using(var bytes=new MemoryStream()){
                foreach(Match m in Regex.Matches(source,literal)){
                    string content=m.Value.Substring(1,m.Value.Length-2);
                    for(int i=0;i<content.Length;i++){
                        if(content[i]=='\\'&&i+1<content.Length){
                            char e=content[++i];
                            if(e=='x'&&i+2<content.Length&&Uri.IsHexDigit(content[i+1])&&Uri.IsHexDigit(content[i+2])){
                                bytes.WriteByte(Byte.Parse(content.Substring(i+1,2),NumberStyles.HexNumber,CultureInfo.InvariantCulture));i+=2;continue;
                            }
                            char decoded=e=='n'?'\n':e=='r'?'\r':e=='t'?'\t':e;
                            var b=System.Text.Encoding.UTF8.GetBytes(new[]{decoded});bytes.Write(b,0,b.Length);
                        }else{
                            int count=Char.IsHighSurrogate(content[i])&&i+1<content.Length&&Char.IsLowSurrogate(content[i+1])?2:1;
                            var b=System.Text.Encoding.UTF8.GetBytes(content.Substring(i,count));bytes.Write(b,0,b.Length);i+=count-1;
                        }
                    }
                }
                return System.Text.Encoding.UTF8.GetString(bytes.ToArray());
            }
        }
        public string T(string key)
        {
            string[] row;string v;
            if(key==null)return "";
            if(values.TryGetValue(key,out row))return row[Array.IndexOf(Codes,Code)];if(key=="auto")key="Auto";
            return shared.TryGetValue(key,out v)?v:key;
        }
        public bool Has(string key){return Code=="en"||values.ContainsKey(key)||shared.ContainsKey(key)||key=="auto"&&shared.ContainsKey("Auto");}
        public int Count {get{return values.Count;}}
    }
}