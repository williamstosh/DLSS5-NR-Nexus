#Requires -Version 7.1
param([switch]$RealInventory,[switch]$ArtworkOnly,[switch]$ManifestNetwork)
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot -Parent
Set-Location $repo
$out=Join-Path $repo ('tmp/nnm/library-'+[guid]::NewGuid().ToString('N'))
if($out -notlike 'D:\*'){throw 'Expected D: project output'}
[void][IO.Directory]::CreateDirectory($out)
$old=@($env:TEMP,$env:TMP,$env:TMPDIR)
$env:TEMP=$env:TMP=$env:TMPDIR=$out
try {
    $harness=Join-Path $out 'Harness.cs'
    $exe=Join-Path $out 'Harness.exe'
    $code=@"
using System;
using System.IO;
using System.Linq;
using System.Collections.Generic;
using NexusSetup;
class Harness {
    static int n;
    static void Check(bool b,string m){if(!b)throw new Exception(m);n++;}
    static void Write(string file,string text){Directory.CreateDirectory(Path.GetDirectoryName(file));File.WriteAllText(file,text);}
    [STAThread] static int Main(string[] a){
        var root=a[0];var fixture=Path.Combine(root,"fixtures");var steam=Path.Combine(fixture,"Steam");
        string gameDir=Path.Combine(steam,@"steamapps\common\Game");
        Write(Path.Combine(gameDir,"game.exe"),"exe");
        Write(Path.Combine(gameDir,"uninstall.exe"),"not a game");
        Write(Path.Combine(steam,@"steamapps\appmanifest_123.acf"),"\"AppState\" { \"appid\" \"123\" \"name\" \"Steam Game\" \"StateFlags\" \"4\" \"installdir\" \"Game\" }");
        string epicDir=Path.Combine(fixture,"EpicGame");Write(Path.Combine(epicDir,"epic.exe"),"exe");
        Write(Path.Combine(fixture,@"Epic\epic.item"),"{\"AppName\":\"epic\",\"MainGameAppName\":\"epic\",\"DisplayName\":\"Epic Game\",\"InstallLocation\":\""+epicDir.Replace("\\","\\\\")+"\",\"LaunchExecutable\":\"epic.exe\"}");
        string xboxDir=Path.Combine(fixture,@"Xbox\Xbox Game\Content");Write(Path.Combine(xboxDir,"xbox.exe"),"exe");
        Write(Path.Combine(xboxDir,"MicrosoftGame.config"),"<Game><Identity Name='Test.Game'/><ShellVisuals DefaultDisplayName='Xbox Game'/><ExecutableList><Executable Name='xbox.exe'/></ExecutableList></Game>");
        var games=NnmLibrary.Scan(fixture);Check(games.Count==3,"3 fixture games");Check(games.Select(g=>g.Store).Distinct().Count()==3,"3 platforms");
        var g1=games.Single(g=>g.Store=="Steam");
        string artworkCache=Path.Combine(steam,@"appcache\librarycache"),artDir=Path.Combine(artworkCache,"123");
        string oldHeader=Path.Combine(artDir,@"a-header\library_header.jpg"),realHero=Path.Combine(artDir,@"z-hero\library_hero.jpg");
        Write(oldHeader,"header");Write(realHero,"hero");
        var heroPaths=NnmLibrary.HeroCandidates(artworkCache,"123",new[]{Path.GetDirectoryName(oldHeader),Path.GetDirectoryName(realHero)});
        Check(heroPaths.First(File.Exists)==realHero,"prefer real Hero across Steam hashed folders, not earlier header");
        string localizedHero=Path.Combine(artDir,@"translated\library_hero_schinese.jpg"),blurredHero=Path.Combine(artDir,@"translated\library_hero_blur.jpg");
        Write(localizedHero,"hero");Write(blurredHero,"blur");
        var localizedPaths=NnmLibrary.HeroCandidates(artworkCache,"123",new[]{Path.GetDirectoryName(localizedHero)});
        Check(localizedPaths.Contains(localizedHero)&&!localizedPaths.Contains(blurredHero),"recognize localized Hero, not blurred asset");
        if(a.Length>1&&a[1]=="artwork"){ Console.WriteLine("PASS "+n);return 0; }
        Check(NnmLibrary.Candidates(g1).Count==1,"exclude uninstall");Check(NnmLibrary.Candidates(g1)[0].Exe.EndsWith("game.exe"),"actual candidate");
        Check(NnmLibrary.Candidates(games.Single(g=>g.Store=="Epic")).Count==1,"Epic launch declaration");
        Check(NnmLibrary.Candidates(games.Single(g=>g.Store=="Xbox")).Count==1,"Xbox launch declaration");
        Check(NnmLibrary.Manual(Path.Combine(gameDir,"game.exe")).Game.Store=="Manual","manual selection");
        Write(Path.Combine(gameDir,"second.exe"),"exe");Check(NnmLibrary.Candidates(g1).Count==2,"ambiguous candidates");
        var manifest=NnmManifest.Parse("{\"version\":1,\"engineHintOverrides\":{\"Steam Game\":\"Example Engine\"},\"launchExeOverrides\":{\"Steam Game\":\"game.exe\"}}");
        Check(manifest.Engine(g1)=="Example Engine","engine hint");Check(manifest.CandidateHints(g1).Count==1,"safe manifest path");
        var bad=NnmManifest.Parse("{\"version\":1,\"installPathOverrides\":{\"Steam Game\":\"..\"},\"launchExeOverrides\":{\"Steam Game\":\"game.exe\"}}");
        Check(bad.CandidateHints(g1).Count==0,"reject escaping manifest path");
        Write(Path.Combine(gameDir,@"bin\preferred.exe"),"exe");Write(Path.Combine(gameDir,@"bin\uninstall.exe"),"exe");
        var pathOnly=NnmManifest.Parse("{\"version\":2,\"installPathMigrations\":{\"Steam Game\":\"missing\"},\"installPathOverrides\":{\"Steam Game\":\"bin\"},\"graphicsApiOverrides\":{\"Steam Game\":\"DX11, DX12\"},\"thirtyTwoBitGames\":[\"Steam Game\"]}");
        Check(pathOnly.CandidateHints(g1).Count==1&&pathOnly.CandidateHints(g1)[0].Exe.EndsWith("preferred.exe"),"path only existing candidate and migration fallback");
        var ranked=NnmLibrary.Candidates(g1,pathOnly);Check(ranked.Count==3&&ranked[0].Exe.EndsWith("preferred.exe")&&ranked.All(x=>x.Api=="Auto"),"rank existing candidates, leave real API auto");
        Check(pathOnly.SourceHint(g1).Contains("RHI manifest 2")&&pathOnly.SourceHint(g1).Contains("DX11, DX12")&&pathOnly.BitnessHint(g1)=="x86","source-labelled API and architecture hints");
        var both=NnmManifest.Parse("{\"version\":2,\"thirtyTwoBitGames\":[\"Steam Game\"],\"sixtyFourBitGames\":[\"Steam Game\"]}");Check(both.BitnessHint(g1)==null,"conflicting architecture remains unknown");
        string cache=Path.Combine(root,"manifest-cache");Directory.CreateDirectory(cache);Check(NnmManifest.Load(cache,false)==null,"cold offline cache optional");Write(Path.Combine(cache,"rhi-public-manifest.json"),"{\"version\":2}");Check(NnmManifest.Load(cache,false).Version=="2","warm offline cache");
        var contract=(IDictionary<string,object>)new System.Web.Script.Serialization.JavaScriptSerializer{MaxJsonLength=8000000}.DeserializeObject(NnmGeneratedContract.Get("2.3.0"));
        var historical=new NnmConfigDocument{Contract=contract};
        var labels=new HashSet<string>();
        foreach(object raw in (object[])contract["fields"]){var field=(IDictionary<string,object>)raw;labels.Add(Convert.ToString(field["label"]));labels.Add(Convert.ToString(field["group"]));object choices;if(field.TryGetValue("choices",out choices)&&choices is IDictionary<string,object>)foreach(var choice in (IDictionary<string,object>)choices)labels.Add(Convert.ToString(choice.Value));}
        foreach(string lang in NnmLanguage.Codes){var l=new NnmLanguage(lang);Check(l.Count>=50&&l.T("Install").Length>0&&l.T("Feedback").Length>0,"language "+lang);var missing=labels.Where(x=>x.Length>0&&NnmConfigService.Translate(historical,lang,x)==null&&!l.Has(x)).ToArray();Check(missing.Length==0,"Historical configuration labels "+lang+": "+String.Join(", ",missing));Check(new[]{"Pending","Applying","Saved","Failed","Interrupted"}.All(x=>l.Has(x)&&l.T(x).Length>0),"runtime receipt labels "+lang);}
        var privacy=new Dictionary<string,string>{{"Game","Test"},{"Error",@"C:\Users\private\file.ini token=ab123 ghp_privateToken private@example.com"},{"Password","not-public"}};
        var report=NnmFeedback.Preview(privacy);
        Check(!report.Contains("private")&&!report.Contains("ab123")&&!report.Contains("not-public"),"redaction and allowlist");
        Check(NnmFeedback.Redact("authorization: bearer SOME_SECRET")=="<redacted>","authorization redaction");
        if(a.Length>1&&a[1]=="manifest-network"){System.Net.ServicePointManager.SecurityProtocol=System.Net.SecurityProtocolType.Tls12;var fresh=Path.Combine(root,"official-manifest");var live=NnmManifest.Load(fresh,true);Check(live!=null&&File.Exists(Path.Combine(fresh,"rhi-public-manifest.json")),"actual public manifest download and cache");Check(NnmManifest.Load(fresh,false).Version==live.Version,"offline cache re-read");Console.WriteLine("RHI_MANIFEST_VERSION "+live.Version);}
        if(a.Length>1&&a[1]=="real"){var real=NnmLibrary.Scan();Console.WriteLine("REAL_STORE_COUNTS "+String.Join(", ",real.GroupBy(x=>x.Store).Select(g=>g.Key+"="+g.Count())));var stray=real.FirstOrDefault(g=>g.Store=="Steam"&&g.Id=="1332010");if(stray!=null)Console.WriteLine("REAL_STEAM_ARTWORK cover="+(NnmLibrary.Artwork(stray,false,320)!=null)+" hero="+(NnmLibrary.Artwork(stray,true,1280)!=null));}
        Console.WriteLine("PASS "+n);return 0;
    }
}
"@
    [IO.File]::WriteAllText($harness,$code,[Text.UTF8Encoding]::new($false))
    $csc=Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    $wpf=Join-Path (Split-Path $csc -Parent) 'WPF'
    $src=Join-Path $repo 'distribution/installer'
    $files=@('Catalog.cs','CatalogSteamTypes.cs','CatalogSteamLabels.cs','GameSelection.cs','NnmLibrary.cs','NnmLanguage.cs','NnmManifest.cs','NnmFeedback.cs','config/NnmGeneratedContract.cs','config/NnmConfigService.cs')|ForEach-Object {Join-Path $src $_}
    $arguments=@('/nologo','/platform:x64','/target:exe','/langversion:5','/codepage:65001',('/out:'+$exe),'/r:System.Xaml.dll','/r:System.Web.Extensions.dll','/r:System.Xml.Linq.dll','/r:System.IO.Compression.dll','/r:System.IO.Compression.FileSystem.dll',('/r:'+$wpf+'/WindowsBase.dll'),('/r:'+$wpf+'/PresentationCore.dll'),('/resource:'+$src+'/data/NnmStrings.tsv,NNM.Strings'))
    foreach($lang in Get-ChildItem (Join-Path $repo 'ui/lang') -Filter '*.hpp'){$arguments+=('/resource:'+$lang.FullName+',NNM.Lang.'+$lang.BaseName)}
    & $csc @arguments @files $harness
    if($LASTEXITCODE){throw 'Compilation failed'}
    if($ArtworkOnly){& $exe $out 'artwork'}elseif($RealInventory){& $exe $out 'real'}elseif($ManifestNetwork){& $exe $out 'manifest-network'}else{& $exe $out}
    if($LASTEXITCODE){throw 'Manager library test failed'}
}finally{$env:TEMP=$old[0];$env:TMP=$old[1];$env:TMPDIR=$old[2]}
