using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Text.RegularExpressions;
using System.Threading;
using System.Windows.Forms;

static class Updater
{
    [STAThread]
    static void Main(string[] args)
    {
        bool silent = args.Length > 0 && args[0] == "/silent";
        try
        {
            ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
            if (silent) Thread.Sleep(30000); // give the network time to come up
            string json;
            using (var web = new WebClient())
            {
                web.Headers.Add("User-Agent", "iRigenUpdater");
                json = web.DownloadString("https://api.github.com/repos/" + Build.Repo + "/releases/latest");
            }
            var tag = Regex.Match(json, "\"tag_name\"\\s*:\\s*\"v?([0-9.]+)\"");
            if (!tag.Success) throw new Exception("No release found.");
            string latest = tag.Groups[1].Value;
            if (new Version(latest) <= new Version(Build.Version))
            {
                if (!silent) MessageBox.Show("iRigen " + Build.Version + " is up to date.", "iRigen");
                return;
            }
            if (MessageBox.Show("iRigen " + latest + " is available. Close your DAW, then press Yes to install it.",
                    "iRigen", MessageBoxButtons.YesNo) != DialogResult.Yes) return;
            string file = Path.Combine(Path.GetTempPath(), "iRigen-Setup-" + Guid.NewGuid().ToString("N") + ".exe");
            using (var web = new WebClient())
                web.DownloadFile("https://github.com/" + Build.Repo + "/releases/download/v" + latest + "/iRigen-Setup.exe", file);
            Process.Start(new ProcessStartInfo(file, "/SILENT") { UseShellExecute = true });
        }
        catch (Exception e)
        {
            if (!silent) MessageBox.Show("Update failed: " + e.Message, "iRigen");
        }
    }
}
