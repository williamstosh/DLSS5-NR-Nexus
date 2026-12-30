using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Threading;
using RowData = System.Collections.Generic.IDictionary<string,object>;

namespace NexusSetup
{
    public sealed partial class NnmWindow
    {
        Button compatibility;
        NnmDatabase database;
        string databaseRoot;
        bool databaseLoading;

        async Task LoadDatabase()
        {
            string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            bool isolated = fixture != null || !String.Equals(stateRoot, Path.Combine(local, "NR Nexus Manager"), StringComparison.OrdinalIgnoreCase);
            databaseRoot = isolated ? Path.Combine(stateRoot, "Database") : Path.Combine(local, "NR Nexus", "Database");
            Closed += (s,e) => StopContributionWorker();
            // Resume only batches explicitly authorized before this launch.
            var resume = StartContribution(Community(), null);
            databaseLoading = true;
            try {
                var baseline = await Task.Run(() => NnmDatabaseCache.Baseline(offlineAssets));
                database = await Task.Run(() => NnmDatabaseCache.Load(databaseRoot, baseline));
                if (!isolated && offlineAssets == null)
                    database = await Task.Run(() => NnmDatabaseCache.Refresh(databaseRoot, baseline));
            } catch (Exception ex) {
                // Keep the last validated offline view. Database availability has
                // no bearing on install, update, launch or renderer inspection.
                Trace.TraceWarning("Scene Feed database: {0}", ex.GetType().Name);
            } finally { databaseLoading = false; }
            try { await resume; } catch (Exception) { }
        }

        RowData SelectedDatabaseGame()
        {
            return database == null ? null : database.Match(selected, target == null ? null : target.Exe);
        }

        void ShowDatabaseLicenses(Window owner)
        {
            var notices = database == null ? null : database.Notices;
            if (notices == null) return;
            var dialog = Dialog(T("Database licenses"), 780, 570);
            dialog.Owner = owner;
            var grid = new Grid { Margin = new Thickness(18) };
            grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            grid.RowDefinitions.Add(new RowDefinition());
            grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            dialog.Content = grid;
            var files = Combo(NnmDatabase.LicenseNames, "DatabaseLicenseFile");
            AutomationProperties.SetName(files, T("Database licenses"));
            var text = ReportInput("Database licenses", "DatabaseLicenseText", 2);
            text.IsReadOnly = true;
            files.SelectionChanged += (s,e) => text.Text = notices.Str((string)files.SelectedItem);
            files.SelectedIndex = 0;
            Row(grid, files, 0);
            Row(grid, text, 1);
            Row(grid, CloseDialog(dialog, "CloseDatabaseLicenses"), 2);
            dialog.ShowDialog();
        }

        string LocalText(RowData text)
        {
            return text.Str(lang.Code.StartsWith("zh-", StringComparison.Ordinal) ? "zh" : "en");
        }

        static readonly string[] ResultKeys = { "Unknown", "Works", "Partly works", "Does not work", "Off" };

        string ReportSummary(RowData report)
        {
            var lines = NnmDatabase.Features.Select(key => {
                var result = report.Obj("results").Obj(key);
                var status = T(ResultKeys[Math.Max(0, Array.IndexOf(NnmDatabase.Statuses, result.Str("status")))]);
                var info = new[] { result.Str("algorithm"), result.Str("path"),
                    result.Str("motion").Length == 0 ? "" : "M " + result.Str("motion"),
                    result.Str("depth").Length == 0 ? "" : "D " + result.Str("depth") };
                return key.ToUpperInvariant() + "   " + String.Join("  ·  ", new[] { status }.Concat(info.Where(s => s.Length > 0)));
            });
            var hw = report.Obj("hardware");
            var dimensions = report.Obj("resolution");
            string size = dimensions["render"] == null ? "" :
                T("Render resolution") + " " + String.Join("×", (object[])dimensions["render"]);
            if (dimensions["output"] != null)
                size += (size.Length == 0 ? T("Display") + " " : " → ") + String.Join("×", (object[])dimensions["output"]);
            var metrics = report.Obj("metrics");
            var readings = new[] { size, metrics.Str("display_fps").Length > 0 ? T("Display") + " " + metrics.Str("display_fps") + " FPS" : "",
                metrics.Str("p99_ms").Length > 0 ? "P99 " + metrics.Str("p99_ms") + " ms" : "",
                metrics.Str("p999_ms").Length > 0 ? "P99.9 " + metrics.Str("p999_ms") + " ms" : "" };
            var facts = new[] { report.Str("api").ToUpperInvariant(), report.Str("route"), hw.Str("gpu"),
                hw.Str("driver"), report.Str("game_build"), report.Str("nexus_build").Length == 0 ? "" : "NR Nexus " + report.Str("nexus_build") };
            string notes = report.Obj("notes") == null ? report.Str("notes") : LocalText(report.Obj("notes"));
            return String.Join("\n", new[] { String.Join("  ·  ", facts.Where(s => s.Length > 0)) }
                .Concat(lines).Concat(new[] { String.Join("  ·  ", readings.Where(s => s.Length > 0)), notes }).Where(s => s.Length > 0));
        }

        void CompatibilityLayout(Window dialog, out StackPanel body, out WrapPanel actions)
        {
            var grid = new Grid { Margin = new Thickness(20, 16, 20, 16) };
            grid.RowDefinitions.Add(new RowDefinition());
            grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            body = Stack();
            Row(grid, new ScrollViewer { Content = body, VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
                HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled }, 0);
            actions = new WrapPanel { Margin = new Thickness(0, 12, 0, 0) };
            Row(grid, actions, 1);
            KeyboardNavigation.SetTabNavigation(grid, KeyboardNavigationMode.Cycle);
            dialog.Content = grid;
        }

        Button CloseDialog(Window dialog, string id)
        {
            var button = Btn("Close", id, () => dialog.Close());
            button.IsCancel = true;
            return button;
        }


        Task communityTask;
        CancellationTokenSource communityRunCancel;
        bool communityClosing;

        string ContributionDatabaseRoot()
        {
            string root = databaseRoot;
            if (root == null) {
                string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
                bool isolated = fixture != null || !String.Equals(stateRoot, Path.Combine(local, "NR Nexus Manager"), StringComparison.OrdinalIgnoreCase);
                root = isolated ? Path.Combine(stateRoot, "Database") : Path.Combine(local, "NR Nexus", "Database");
            }
            return root;
        }

        NnmCommunity Community()
        {
            return new NnmCommunity(Path.Combine(ContributionDatabaseRoot(), "Contribution"), fixture != null);
        }

        NnmDatabase ReadContributionCatalog(NnmDatabase current, string root)
        {
            if (current != null) return current;
            try {
                return NnmDatabaseCache.Load(root, NnmDatabaseCache.Baseline(offlineAssets));
            } catch (Exception) {
                // Existing observations remain eligible when the catalog is
                // unavailable. Exact historical sidecars can still be read.
                return null;
            }
        }

        Task StartContribution(NnmCommunity store, Func<bool> authorize, Func<string, CommunityResponse> send = null)
        {
            if (communityClosing) return Task.FromResult(false);
            if (communityTask != null && !communityTask.IsCompleted) return communityTask;
            if (communityRunCancel != null) communityRunCancel.Dispose();
            var cancellation = new CancellationTokenSource();
            communityRunCancel = cancellation;
            communityTask = Task.Run(() => {
                if (authorize == null || authorize())
                    store.Run(cancellation.Token, send);
                else
                    throw new IOException("Could not save the contribution queue.");
            });
            return communityTask;
        }

        void StopContributionWorker()
        {
            communityClosing = true;
            if (communityTask != null && !communityTask.IsCompleted && communityRunCancel != null)
                communityRunCancel.Cancel();
        }

        string ContributionSummary(RowData item)
        {
            var report = item.Obj("report");
            var identity = item.Obj("identity");
            if (report == null) return "";
            string gameId = report.Str("game_id");
            var entry = identity.Str("platform") == "steam" ? new GameEntry { Store = "Steam", Id = identity.Str("app_id") } : null;
            var profile = database == null ? null : database.Match(entry, identity.Str("executable"));
            if (profile != null && profile.Str("game_id") != gameId) profile = null;
            string name = profile != null ? LocalText(profile.Obj("name")) : gameId;
            if (String.IsNullOrEmpty(name))
                name = identity.Str("executable") + " (" + T("Unknown") + ")";
            string observations = String.Join("\n", item.Rows("observations").Select(o =>
                o.Str("consumer").ToUpperInvariant() + "  " + o.Str("field") + ": " + o.Str("status") +
                (o.Str("source").Length == 0 ? "" : "  ·  " + o.Str("source"))));
            return name + "\n" + ReportSummary(report) + "\n" + T("Scene Feed rules") + ": " + item.Str("rule_count") +
                "  ·  " + T("Calibration events") + ": " + item.Str("calibration_count") +
                (observations.Length == 0 ? "" : "\n" + observations);
        }

        internal void AddContribution(Window dialog, StackPanel body, NnmCommunity store, Func<string, CommunityResponse> send = null)
        {
            var title = Label(T("You can make Nexus smarter, too!"), 22);
            title.FontWeight = FontWeights.SemiBold;
            body.Children.Add(title);
            var description = Label(T("Submit new results from this and previously played games. Results stay private pending review. No account, logs or screenshots."), 14, Muted);
            description.Margin = new Thickness(0, 6, 0, 6);
            body.Children.Add(description);
            body.Children.Add(Label(T("The submission includes technical data such as game and graphics hardware versions, but not textures, paths or device identifiers. New results require another click."), 13, Muted));
            body.Children.Add(Label(T("The network provider handles the connection. Nexus does not store a network address as a contributor identity."), 13, Muted));
            var count = Label(T("Preparing contribution..."), 15);
            count.Name = "CommunityCounts";
            count.Margin = new Thickness(0, 12, 0, 6);
            body.Children.Add(count);
            var status = Label("", 14, Accent);
            status.Name = "CommunityStatus";
            status.Margin = new Thickness(0, 4, 0, 8);
            body.Children.Add(status);
            var actions = new WrapPanel();
            body.Children.Add(actions);
            var details = new Expander { Name = "ContributionDetails", Header = T("Contribution details"),
                Foreground = Text, Margin = new Thickness(0, 6, 0, 12) };
            AutomationProperties.SetName(details, T("Contribution details"));
            var detailList = Stack();
            details.Content = detailList;
            body.Children.Add(details);
            string catalogRoot = ContributionDatabaseRoot();
            bool refreshing = false, refreshAgain = false, closed = false, localAction = false, preparationFailed = false;
            Button submit = null, retry = null, export = null, cancelUpload = null;
            CommunityPreview latest = null;
            Func<Task> refresh = async () => {
                if (closed) return;
                if (refreshing) { refreshAgain = true; return; }
                refreshAgain = false;
                refreshing = true;
                try {
                    var value = await Task.Run(() => store.Preview());
                    if (closed) return;
                    latest = value;
                    bool running = communityTask != null && !communityTask.IsCompleted;
                    count.Text = T("Games") + ": " + value.Games + "    ·    " +
                        T("Observations and candidates") + ": " + (value.ObservationCount + value.RuleCount) + "\n" +
                        T("Calibration events") + ": " + value.CalibrationCount + "\n" +
                        T("Received") + ": " + value.Received + "    ·    " + T("Pending") + ": " + value.Pending +
                        (value.Invalid == 0 ? "" : "\n" + T("Results excluded locally") + ": " + value.Invalid) +
                        (value.Unassociated == 0 ? "" : "\n" + T("Historical results waiting for game identity") + ": " + value.Unassociated);
                    if (preparationFailed) {
                        status.Text = T("Could not prepare the contribution. Try again.");
                    } else if (value.State == "cancelled" && value.Pending != 0) {
                        status.Text = T("Upload cancelled. Unreceived results are kept locally.");
                    } else if (value.Pending != 0 && !value.Configured && send == null) {
                        status.Text = T("Saved locally. Online intake is not configured.");
                    } else if (running || localAction) {
                        status.Text = T("Preparing contribution...");
                    } else if (value.Pending != 0 || value.State == "failed") {
                        status.Text = T("Some results are still pending. You can retry or export them.");
                    } else if (value.State == "received" && value.Received != 0) {
                        status.Text = T("Results received. Awaiting review.");
                    } else if (value.Records == 0) {
                        status.Text = T("No new results to contribute.");
                    } else {
                        status.Text = "";
                    }
                    submit.IsEnabled = !running && !localAction && value.Records > 0;
                    retry.IsEnabled = !running && !localAction && value.Pending > 0 && (value.Configured || send != null);
                    cancelUpload.IsEnabled = !localAction && value.State == "active" && value.Pending > 0;
                    export.IsEnabled = !localAction && value.Pending > 0;
                    if (details.IsExpanded) {
                        detailList.Children.Clear();
                        foreach (var item in value.Summaries) {
                            var summary = Label(ContributionSummary(item), 14);
                            summary.Margin = new Thickness(0, 4, 0, 12);
                            detailList.Children.Add(summary);
                        }
                        if (value.Invalid != 0)
                            detailList.Children.Add(Label(T("Results excluded locally") + ": " + value.Invalid, 13, Muted));
                        if (value.Unassociated != 0)
                            detailList.Children.Add(Label(T("Historical results waiting for game identity") + ": " + value.Unassociated, 13, Muted));
                    }
                } catch (Exception) {
                    if (!closed) status.Text = T("Some results are still pending. You can retry or export them.");
                } finally { refreshing = false; }
            };
            Func<bool, Task> start = async retryOnly => {
                preparationFailed = false;
                submit.IsEnabled = retry.IsEnabled = false;
                status.Text = T("Preparing contribution...");
                try {
                    var current = database;
                    Func<bool> authorize = retryOnly ? (Func<bool>)store.Retry : () => {
                        store.SynchronizeHistory(ReadContributionCatalog(current, catalogRoot));
                        return store.Freeze();
                    };
                    await StartContribution(store, authorize, send);
                } catch (Exception) {
                    preparationFailed = true;
                }
                await refresh();
            };
            submit = Btn("Contribute my game results", "SendAnonymousGameResults", async () => await start(false), true);
            retry = Btn("Retry pending results", "RetryCommunityResults", async () => await start(true));
            cancelUpload = Btn("Cancel pending upload", "CancelCommunityUpload", async () => {
                localAction = true;
                try {
                    if (await Task.Run(() => store.Cancel())) {
                        if (communityRunCancel != null && communityTask != null && !communityTask.IsCompleted)
                            communityRunCancel.Cancel();
                    }
                } finally { localAction = false; }
                await refresh();
            });
            export = Btn("Export pending results", "ExportCommunityResults", async () => {
                using (var picker = new System.Windows.Forms.FolderBrowserDialog()) {
                    picker.Description = T("Export pending results");
                    if (picker.ShowDialog() != System.Windows.Forms.DialogResult.OK) return;
                    localAction = true;
                    try {
                        status.Text = T(await Task.Run(() => store.Export(picker.SelectedPath)) ? "Saved" :
                            "Could not export pending results. Check the save folder or try again.");
                    } finally { localAction = false; }
                }
            });
            foreach (var b in new[] { submit, retry, cancelUpload, export }) {
                b.IsEnabled = false;
                b.Content = Label((string)b.Content, 14);
                b.MaxWidth = 275;
                actions.Children.Add(b);
            }
            actions.SizeChanged += (s,e) => {
                foreach (Button b in actions.Children) b.MaxWidth = Math.Max(100, e.NewSize.Width - 6);
            };
            details.Expanded += async (s,e) => await refresh();
            // While a transfer is in progress, show real journal counts even
            // if the other host is doing the sending. No polling while closed.
            var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
            timer.Tick += async (s,e) => {
                if (refreshAgain || latest == null || (latest.State == "active" && (latest.Configured || send != null)) || communityTask != null && !communityTask.IsCompleted)
                    await refresh();
            };
            dialog.Loaded += async (s,e) => {
                localAction = true;
                var current = database;
                try {
                    await Task.Run(() => store.SynchronizeHistory(ReadContributionCatalog(current, catalogRoot)));
                } catch (Exception) {
                    // An unassociated historical record is shown locally;
                    // it cannot prevent submitting other valid observations.
                } finally { localAction = false; }
                if (!closed) {
                    timer.Start();
                    await refresh();
                }
            };
            dialog.Closed += (s,e) => { closed = true; timer.Stop(); };
        }

        void ShowCompatibility()
        {

            var dialog = Dialog(T("Compatibility"), 760, 660);
            StackPanel body;
            WrapPanel actions;
            CompatibilityLayout(dialog, out body, out actions);
            AddContribution(dialog, body, Community());
            if (selected == null) {
                actions.Children.Add(CloseDialog(dialog, "CloseCompatibility"));
                dialog.ShowDialog();
                return;
            }
            var game = SelectedDatabaseGame();
            var gameHeading = Label(selected.Name, 20);
            gameHeading.Margin = new Thickness(0, 10, 0, 4);
            body.Children.Add(gameHeading);
            if (game != null) {
                var facts = new[] { game.Str("game_id"), game.Str("engine"), game.Str("engine_version"), "Scene Feed v" + database.Version };
                body.Children.Add(Label(String.Join("  ·  ", facts.Where(s => s.Length > 0)), 14, Muted));
                if (game.Rows("settings").Any()) {
                    var title = Label(T("Recommended settings"), 17, Accent);
                    title.Margin = new Thickness(0, 18, 0, 4);
                    body.Children.Add(title);
                    foreach (var setting in game.Rows("settings")) {
                        var text = Label(LocalText(setting));
                        text.Margin = new Thickness(0, 2, 8, 4);
                        body.Children.Add(text);
                    }
                }
            }
            var reports = game == null ? new RowData[0] : database.Reports(game.Str("game_id")).ToArray();
            var heading = Label(T("Compatibility reports") + "  (" + reports.Length + ")", 17, Accent);
            heading.Margin = new Thickness(0, 18, 0, 4);
            body.Children.Add(heading);
            if (reports.Length == 0) {
                body.Children.Add(Label(database == null && databaseLoading ? T("Preparing…") : T("No matching reports yet."), 14, Muted));
            } else {
                var choices = Combo(reports.Select(r => r.Str("date") + "  ·  " + r.Str("source") + "  ·  " + r.Str("report_id")), "ReportHistory");
                AutomationProperties.SetName(choices, T("Compatibility reports"));
                var summary = Label("");
                summary.Margin = new Thickness(4, 8, 8, 4);
                choices.SelectionChanged += (s,e) => { if (choices.SelectedIndex >= 0) summary.Text = ReportSummary(reports[choices.SelectedIndex]); };
                choices.SelectedIndex = 0;
                body.Children.Add(choices);
                body.Children.Add(summary);
            }
            actions.Children.Add(Btn("Manual report options", "SubmitCompatibilityReport", () => EditCompatibilityReport(dialog)));
            actions.Children.Add(CloseDialog(dialog, "CloseCompatibility"));
            dialog.ShowDialog();
        }

        TextBox ReportInput(string key, string name, int lines = 1)
        {
            var input = new TextBox { Name = name, Padding = new Thickness(7, 4, 7, 4),
                Margin = new Thickness(0, 3, 8, 8), MinHeight = 30, MinLines = lines,
                Background = Surface, Foreground = Text, BorderBrush = BorderBrushColor, CaretBrush = Text,
                AcceptsReturn = lines > 1, TextWrapping = lines > 1 ? TextWrapping.Wrap : TextWrapping.NoWrap,
                VerticalScrollBarVisibility = lines > 1 ? ScrollBarVisibility.Auto : ScrollBarVisibility.Disabled };
            AutomationProperties.SetName(input, T(key));
            return input;
        }

        ComboBox ReportChoice(Panel parent, string key, string id, string[] options)
        {
            var group = Stack();
            group.Margin = new Thickness(0, 4, 8, 8);
            group.Children.Add(Label(T(key), 14, Muted));
            var combo = Combo(options, id);
            combo.MinWidth = 128;
            AutomationProperties.SetName(combo, T(key));
            group.Children.Add(combo);
            parent.Children.Add(group);
            return combo;
        }

        void EditCompatibilityReport(Window owner)
        {
            var game = SelectedDatabaseGame();
            string exactId = game.Str("game_id");
            string app = NnmDatabase.SteamId(selected);
            string proposed = exactId.Length != 0 ? exactId : app == null ? "" : "steam-" + app;
            bool installed = plan != null && Installed(plan);
            var packet = NnmCompatibilityReport.New(proposed, installed ? plan.InstalledVersion : null,
                null, installed ? (plan.Native ? "native" : "bridge") : null);
            var dialog = Dialog(T("Submit compatibility report"), 700, 610);
            dialog.Owner = owner;
            StackPanel body;
            WrapPanel actions;
            CompatibilityLayout(dialog, out body, out actions);
            body.Children.Add(Label(selected.Name, 22));
            body.Children.Add(Label(T("Review and edit the report before sharing. Nothing is uploaded automatically."), 14, Muted));
            var idLabel = Label(T("Game ID (e.g. the-forest)"), 14, Muted);
            idLabel.Margin = new Thickness(0, 12, 0, 0);
            body.Children.Add(idLabel);
            var id = ReportInput("Game ID (e.g. the-forest)", "CompatibilityGameId");
            id.MaxLength = 160;
            body.Children.Add(id);
            var choices = new WrapPanel();
            var api = ReportChoice(choices, "API", "ReportApi", new[] { T("Unknown") }.Concat(NnmDatabase.Apis.Select(x => x.ToUpperInvariant())).ToArray());
            var route = ReportChoice(choices, "Route", "ReportRoute", new[] { T("Unknown"), T("native"), "Bridge", "Carrier" });
            body.Children.Add(choices);
            var results = new WrapPanel();
            var statuses = NnmDatabase.Features.Select(k => ReportChoice(results, k.ToUpperInvariant(), "Report" + k, ResultKeys.Select(T).ToArray())).ToArray();
            body.Children.Add(results);
            var notes = ReportInput("Notes (optional, no personal details)", "ReportNotes", 3);
            notes.MaxLength = 2048;
            notes.MaxLines = 6;
            body.Children.Add(Label(T("Notes (optional, no personal details)"), 14, Muted));
            body.Children.Add(notes);
            var hardware = new CheckBox { Name = "IncludeCompatibilityHardware", Content = T("Include GPU and driver"), Foreground = Text, Margin = new Thickness(0, 4, 4, 8) };
            body.Children.Add(hardware);
            var include = new CheckBox { Name = "IncludeCompatibilityRules", Content = T("Include local rules"), Foreground = Text, Margin = new Thickness(0, 4, 4, 8) };
            body.Children.Add(include);
            var feedbackText = Label("", 14, Accent);
            body.Children.Add(feedbackText);

            Action fill = () => {
                var report = packet.Obj("report");
                id.Text = report.Str("game_id");
                api.SelectedIndex = 1 + Array.IndexOf(NnmDatabase.Apis, report.Str("api"));
                route.SelectedIndex = 1 + Array.IndexOf(NnmDatabase.Routes, report.Str("route"));
                for (int i = 0; i < statuses.Length; i++)
                    statuses[i].SelectedIndex = Array.IndexOf(NnmDatabase.Statuses, report.Obj("results").Obj(NnmDatabase.Features[i]).Str("status"));
                notes.Text = report.Obj("notes") == null ? report.Str("notes") : LocalText(report.Obj("notes"));
                include.IsChecked = false;
                include.Visibility = NnmDatabase.ArrayOf(packet, "rules").Length == 0 ? Visibility.Collapsed : Visibility.Visible;
                hardware.IsChecked = false;
                hardware.Visibility = report.Obj("hardware").Values.Any(x => x != null) ? Visibility.Visible : Visibility.Collapsed;
                feedbackText.Text = "";
            };
            fill();
            actions.Children.Add(Btn("Import report", "ImportCompatibilityReport", () => {
                var picker = new Microsoft.Win32.OpenFileDialog { Filter = "JSON (*.json)|*.json", CheckFileExists = true };
                string reports = Path.Combine(databaseRoot, "Reports");
                if (Directory.Exists(reports)) picker.InitialDirectory = reports;
                if (picker.ShowDialog(dialog) != true) return;
                try {
                    using (var input = File.OpenRead(picker.FileName))
                        packet = NnmCompatibilityReport.Parse(NnmDatabaseCache.ReadBounded(input, NnmCompatibilityReport.Limit), exactId.Length == 0 ? null : exactId);
                    fill();
                } catch (Exception) { feedbackText.Text = T("Check the game ID and report fields."); feedbackText.BringIntoView(); }
            }));
            actions.Children.Add(Btn("Preview report", "PreviewCompatibilityReport", () => {
                if (!NnmDatabase.IsId(id.Text.Trim())) {
                    feedbackText.Text = T("Use a public game ID with lowercase letters, digits, dots, hyphens or underscores.");
                    id.Focus();
                    feedbackText.BringIntoView();
                    return;
                }
                var report = packet.Obj("report");
                report["game_id"] = id.Text.Trim();
                report["api"] = api.SelectedIndex > 0 ? NnmDatabase.Apis[api.SelectedIndex - 1] : null;
                report["route"] = route.SelectedIndex > 0 ? NnmDatabase.Routes[route.SelectedIndex - 1] : null;
                for (int i = 0; i < statuses.Length; i++)
                    report.Obj("results").Obj(NnmDatabase.Features[i])["status"] = NnmDatabase.Statuses[statuses[i].SelectedIndex];
                if (report.Obj("notes") == null || LocalText(report.Obj("notes")) != notes.Text)
                    report["notes"] = String.IsNullOrWhiteSpace(notes.Text) ? null : notes.Text;
                try {
                    var preview = new NnmCompatibilityReport(packet, include.IsChecked == true, hardware.IsChecked == true);
                    feedbackText.Text = "";
                    PreviewCompatibilityReport(dialog, preview, include.IsChecked == true, hardware.IsChecked == true);
                } catch (Exception) { feedbackText.Text = T("Check the game ID and report fields."); feedbackText.BringIntoView(); }
            }, true));
            actions.Children.Add(CloseDialog(dialog, "CloseCompatibilityReport"));
            dialog.Loaded += (s,e) => id.Focus();
            dialog.ShowDialog();
        }

        void PreviewCompatibilityReport(Window owner, NnmCompatibilityReport preview, bool includeRules, bool includeHardware)
        {
            var dialog = Dialog(T("Preview"), 780, 560);
            dialog.Owner = owner;
            var grid = new Grid { Margin = new Thickness(18) };
            grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            grid.RowDefinitions.Add(new RowDefinition());
            grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            dialog.Content = grid;
            Row(grid, Label(T("Opening a draft sends its contents to GitHub. You decide whether to publish it."), 14, Muted), 0);
            var editor = ReportInput("Preview", "CompatibilityReportPreview", 2);
            editor.Text = preview.Preview;
            Row(grid, editor, 1);
            var message = Label("", 14, Accent);
            Row(grid, message, 2);
            Action<bool> output = open => {
                try {
                    var data = NnmCompatibilityReport.Parse(NnmDatabase.Utf8.GetBytes(editor.Text), null);
                    var clean = new NnmCompatibilityReport(data, includeRules, includeHardware);
                    if (editor.Text != clean.Preview) {
                        editor.Text = clean.Preview;
                        message.Text = T("Review the updated preview and try again.");
                        editor.Focus();
                        return;
                    }
                    if (!open) {
                        var picker = new Microsoft.Win32.SaveFileDialog { FileName = clean.GameId + "-report.json",
                            Filter = "JSON (*.json)|*.json", DefaultExt = ".json", OverwritePrompt = true };
                        if (picker.ShowDialog(dialog) != true) return;
                        clean.Save(picker.FileName);
                        message.Text = T("Saved");
                        return;
                    }
                    string copy;
                    string url = clean.Draft(out copy);
                    if (copy != null) {
                        if (MessageBox.Show(dialog, T("Copy this long report to paste into the GitHub draft?"),
                            T("Open issue draft"), MessageBoxButton.OKCancel, MessageBoxImage.Question) != MessageBoxResult.OK) return;
                        Clipboard.SetText(copy);
                        message.Text = T("Paste the copied report into the draft and review it before submitting.");
                    }
                    Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
                } catch (InvalidDataException) { message.Text = T("Check the game ID and report fields."); }
                  catch (System.Xml.XmlException) { message.Text = T("Check the game ID and report fields."); }
                  catch (ArgumentException) { message.Text = T("Check the game ID and report fields."); }
                  catch (Exception) { message.Text = T(open ? "Could not open the draft or copy the report. Save the JSON instead." :
                      "Could not export the report. Check the save folder or try again."); }
            };
            var bar = new WrapPanel();
            bar.Children.Add(Btn("Save JSON locally", "SaveCompatibilityReport", () => output(false)));
            bar.Children.Add(Btn("Open GitHub draft", "OpenCompatibilityDraft", () => output(true), true));
            bar.Children.Add(CloseDialog(dialog, "CloseCompatibilityPreview"));
            Row(grid, bar, 3);
            dialog.Loaded += (s,e) => editor.Focus();
            dialog.ShowDialog();
        }
    }
}
