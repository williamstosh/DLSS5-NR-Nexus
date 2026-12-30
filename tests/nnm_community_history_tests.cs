using System;
using System.IO;
using System.Linq;
using System.Collections.Generic;
using Row = System.Collections.Generic.IDictionary<string,object>;

namespace NexusSetup
{
    internal static class NnmCommunityHistoryTests
    {
        static void Check(bool ok, string label)
        {
            if(!ok) throw new InvalidOperationException(label);
            Console.WriteLine("PASS " + label);
        }

        internal static int Main(string[] args)
        {
            try {
                if(args.Length!=1) throw new ArgumentException("Provide synthetic Database root");
                var database=Path.GetFullPath(args[0]);
                var root=Path.Combine(database,"Contribution");
                var catalog=new NnmDatabase(File.ReadAllBytes(Path.Combine(database,"scene-feed.json")));
                var files=Directory.GetFiles(Path.Combine(database,"Learned"),"*.json");
                var hashes=files.ToDictionary(f=>f,f=>NnmAssets.HashText(File.ReadAllText(f)));
                NnmCommunityHistory.Synchronize(root,catalog);
                var store=new NnmCommunity(root,true);
                var before=store.Preview();
                Check(before.Games==2 && before.RuleCount==2 && before.CalibrationCount==2 &&
                    before.ObservationCount==0 && before.Unassociated==0,
                    "NNM-only projects two historical games, no live consumer claims");
                Check(hashes.All(p=>NnmAssets.HashText(File.ReadAllText(p.Key))==p.Value),
                    "original Learned preserved");
                NnmCommunityHistory.Synchronize(root,catalog);
                var after=store.Preview();
                Check(after.Records==before.Records && after.CalibrationCount==before.CalibrationCount,
                    "historical projection idempotent");
                Check(store.Freeze(),"same one-click authorization of recovered rule parts");
                var unknown=Path.Combine(database,"Learned",new string('f',64)+".json");
                File.Copy(files[0],unknown);
                NnmCommunityHistory.Synchronize(root,catalog);
                var pending=store.Preview();
                Check(pending.Unassociated==1 && pending.Games==2,"nonmatching key remains local");
                return 0;
            } catch(Exception e) {
                Console.Error.WriteLine(e);
                return 1;
            }
        }
    }
}
