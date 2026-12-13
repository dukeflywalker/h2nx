using System;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using H2nxSetup.Core;
using Xunit;

namespace H2nxSetup.Tests
{
    public class PathMapTests
    {
        [Fact]
        public void SpacesKept()
        {
            Assert.Equal("/mnt/c/Users/A B/Downloads/Halo 2.iso",
                PathMap.ToWsl(@"C:\Users\A B\Downloads\Halo 2.iso"));
        }

        [Fact]
        public void OtherDriveAndAccentsKept()
        {
            Assert.Equal("/mnt/d/Spiele/Halo 2 (ü).xiso", PathMap.ToWsl(@"D:\Spiele\Halo 2 (ü).xiso"));
        }

        [Fact]
        public void ForwardSlashesAccepted()
        {
            Assert.Equal("/mnt/e/h2.iso", PathMap.ToWsl("E:/h2.iso"));
        }

        [Fact]
        public void NetworkShareRefused()
        {
            var e = Assert.Throws<UserFacingException>(() => PathMap.ToWsl(@"\\server\share\h2.iso"));
            Assert.Contains("copy the disc image to a drive on this PC", e.Message);
        }

        [Fact]
        public void RelativePathRefused()
        {
            Assert.Throws<UserFacingException>(() => PathMap.ToWsl(@"Halo 2.iso"));
        }
    }

    public class SwitchTargetTests
    {
        [Theory]
        [InlineData("E:")]
        [InlineData(@"E:\")]
        [InlineData("e")]
        public void SdCard(string text)
        {
            var t = SwitchTarget.Parse(text);
            Assert.Equal(SwitchTargetKind.SdCard, t.Kind);
            Assert.Equal('E', t.Drive);
            Assert.Equal(new[] { "--sd", "E" }, t.SetupArgs());
        }

        [Theory]
        [InlineData("192.168.0.123:5000", 5000)]
        [InlineData("ftp://192.168.0.123", 5000)]
        [InlineData(" 192.168.0.123 ", 5000)]
        [InlineData("ftp://192.168.0.123:5000/", 5000)]
        [InlineData("192.168.0.123:21", 21)]
        public void Ftp(string text, int port)
        {
            var t = SwitchTarget.Parse(text);
            Assert.Equal(SwitchTargetKind.Ftp, t.Kind);
            Assert.Equal("192.168.0.123", t.Host);
            Assert.Equal(port, t.Port);
            Assert.Equal(new[] { "--to", "192.168.0.123:" + port }, t.SetupArgs());
        }

        [Theory]
        [InlineData("")]
        [InlineData("not an address")]
        [InlineData("192.168.0.123:99999")]
        public void Nonsense(string text)
        {
            Assert.Throws<UserFacingException>(() => SwitchTarget.Parse(text));
        }
    }

    public class WslStatusTests
    {
        [Fact]
        public void NotInstalled()
        {
            Assert.Equal(WslState.Missing, WslStatus.Parse(1,
                "Windows Subsystem for Linux is not installed. You can install by running 'wsl.exe --install'.\r\n" +
                "For more information please visit https://aka.ms/wslinstall\r\n"));
            Assert.Equal(WslState.Missing, WslStatus.Parse(-1, null)); // no wsl.exe at all
            Assert.Equal(WslState.Missing, WslStatus.Parse(1,
                "Der Vorgang konnte nicht gestartet werden.\r\nFehlercode: Wsl/0x8007019e\r\n")); // German Windows
        }

        [Fact]
        public void Installed()
        {
            Assert.Equal(WslState.Ready, WslStatus.Parse(0,
                "Default Distribution: Ubuntu\r\nDefault Version: 2\r\n"));
            Assert.Equal(WslState.Ready, WslStatus.Parse(0, "Default Version: 2\r\n"));
        }

        [Fact]
        public void NeedsRestart()
        {
            Assert.Equal(WslState.NeedsRestart, WslStatus.Parse(1,
                "The requested operation is successful. Changes will not be effective until the system is rebooted.\r\n"));
            Assert.Equal(WslState.NeedsRestart, WslStatus.Parse(3010, ""));
        }

        [Fact]
        public void VirtualizationOff()
        {
            Assert.Equal(WslState.NoVirtualization, WslStatus.Parse(1,
                "Please enable the Virtual Machine Platform Windows feature and ensure virtualization is enabled in the BIOS.\r\n" +
                "For information please visit https://aka.ms/enablevirtualization\r\n" +
                "Error code: Wsl/Service/CreateInstance/CreateVm/HCS/0x80370102\r\n"));
        }
    }

    public class WslTextTests
    {
        [Fact]
        public void Utf16WithoutBom()
        {
            Assert.Equal("h2nx\r\nUbuntu\r\n", WslText.Decode(Encoding.Unicode.GetBytes("h2nx\r\nUbuntu\r\n")));
        }

        [Fact]
        public void Utf16WithBom()
        {
            var b = new byte[] { 0xFF, 0xFE }.Concat(Encoding.Unicode.GetBytes("Default Version: 2")).ToArray();
            Assert.Equal("Default Version: 2", WslText.Decode(b));
        }

        [Fact]
        public void Utf8()
        {
            Assert.Equal("Größe ü", WslText.Decode(Encoding.UTF8.GetBytes("Größe ü")));
        }
    }

    public class WslCommandsTests
    {
        [Fact]
        public void Install()
        {
            Assert.Equal(new[] { "--install", "--no-distribution" }, WslCommands.Install());
        }

        [Fact]
        public void Import()
        {
            Assert.Equal(new[] { "--import", "h2nx", @"C:\Users\A B\AppData\Local\h2nx\wsl", @"C:\x\debian.tar", "--version", "2" },
                WslCommands.Import("h2nx", @"C:\Users\A B\AppData\Local\h2nx\wsl", @"C:\x\debian.tar", 2));
        }

        [Fact]
        public void Run()
        {
            Assert.Equal(new[] { "-d", "h2nx", "-u", "root", "-e", "bash", "/root/bootstrap.sh", "--disc", "/mnt/c/A B/h.iso" },
                WslCommands.Run("h2nx", "bash", "/root/bootstrap.sh", "--disc", "/mnt/c/A B/h.iso"));
        }

        [Fact]
        public void Exists()
        {
            Assert.True(WslCommands.Exists("Ubuntu\r\nh2nx\r\n", "h2nx"));
            Assert.True(WslCommands.Exists("H2NX\r\n", "h2nx"));
            Assert.False(WslCommands.Exists("Ubuntu\r\nh2nx-old\r\n", "h2nx"));
            Assert.False(WslCommands.Exists("", "h2nx"));
            Assert.False(WslCommands.Exists(null, "h2nx"));
        }
    }

    public class WinArgsTests
    {
        [Theory]
        [InlineData(new[] { "a", "b" }, "a b")]
        [InlineData(new[] { "/mnt/c/A B/h.iso" }, "\"/mnt/c/A B/h.iso\"")]
        [InlineData(new[] { "" }, "\"\"")]
        [InlineData(new[] { "say \"hi\"" }, "\"say \\\"hi\\\"\"")]
        [InlineData(new[] { @"C:\A B\" }, "\"C:\\A B\\\\\"")]
        [InlineData(new[] { "Halo 2 (ü)" }, "\"Halo 2 (ü)\"")]
        public void Quoting(string[] args, string expected)
        {
            Assert.Equal(expected, WinArgs.Join(args));
        }
    }

    public class ProgressParserTests
    {
        [Fact]
        public void Lines()
        {
            var p = new ProgressParser();
            var s = p.Feed("@@step lift\r");
            Assert.Equal(ProgressKind.Step, s.Kind);
            Assert.Equal("lift", s.Id);

            var pc = p.Feed("@@percent 42");
            Assert.Equal(ProgressKind.Percent, pc.Kind);
            Assert.Equal(42, pc.Value);
            Assert.Equal(100, p.Feed("@@percent 140").Value);

            var e = p.Feed("@@error disc Your disc image isn't Halo 2 for USA/Europe, or it's damaged.");
            Assert.Equal(ProgressKind.Error, e.Kind);
            Assert.Equal("disc", e.Id);
            Assert.Equal("Your disc image isn't Halo 2 for USA/Europe, or it's damaged.", e.Text);

            Assert.Equal(ProgressKind.Done, p.Feed("@@done").Kind);

            var n = p.Feed("@@note The first start on the Switch will take 15 to 25 minutes (only once).");
            Assert.Equal(ProgressKind.Note, n.Kind);
            Assert.Equal("The first start on the Switch will take 15 to 25 minutes (only once).", n.Text);

            var l = p.Feed("\u001b[1m== Translating the game's code\u001b[0m");
            Assert.Equal(ProgressKind.Log, l.Kind);
            Assert.Equal("== Translating the game's code", l.Text);
            Assert.Equal(ProgressKind.Log, p.Feed("@@percent lots").Kind);
            Assert.Equal(ProgressKind.Log, p.Feed("  @@step indented").Kind);
        }
    }

    public class SpaceCheckTests
    {
        const long GB = 1L << 30;

        [Fact]
        public void FirstTimeNeedsTwenty()
        {
            Assert.Null(SpaceCheck.Problem(25 * GB, false));
            var msg = SpaceCheck.Problem(12 * GB, false);
            Assert.Contains("about 20 GB", msg);
            Assert.Contains("12 GB", msg);
        }

        [Fact]
        public void AgainNeedsLess()
        {
            Assert.Null(SpaceCheck.Problem(5 * GB, true));
            Assert.NotNull(SpaceCheck.Problem(1 * GB, true));
        }
    }

    public class RootfsDownloadTests
    {
        static RootfsDownloadTests()
        {
            RootfsDownload.Delay = _ => Task.CompletedTask;
        }

        static string Fixture(string name)
        {
            return File.ReadAllText(Path.Combine(AppContext.BaseDirectory, "Fixtures", name));
        }

        [Fact]
        public void PicksAmd64()
        {
            Assert.Equal("sha256:ab3b3c8c5159eebfca4376430132d53c4d425f869c765ecbe47177a030da575d",
                RootfsDownload.PickAmd64(Fixture("debian-trixie-slim-index.json")));
        }

        [Fact]
        public void PicksAmd64NotAttestation()
        {
            var idx = "{\"manifests\":[" +
                "{\"digest\":\"sha256:aaa\",\"platform\":{\"architecture\":\"unknown\",\"os\":\"unknown\"}}," +
                "{\"digest\":\"sha256:bbb\",\"platform\":{\"architecture\":\"arm64\",\"os\":\"linux\",\"variant\":\"v8\"}}," +
                "{\"digest\":\"sha256:ccc\",\"platform\":{\"architecture\":\"amd64\",\"os\":\"linux\"}}]}";
            Assert.Equal("sha256:ccc", RootfsDownload.PickAmd64(idx));
        }

        class FakeRegistry : HttpMessageHandler
        {
            public byte[] Layer;
            public string LayerDigest;
            public string ManifestDigest = "sha256:" + new string('1', 64);
            public bool Tamper;
            public int FailFirst;     // blob requests that fail before one works

            protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage req, CancellationToken ct)
            {
                var url = req.RequestUri.ToString();
                byte[] body;
                if (url.StartsWith("https://auth.docker.io/token"))
                    body = Encoding.UTF8.GetBytes("{\"token\":\"t\"}");
                else if (url.EndsWith("/manifests/trixie-slim"))
                    body = Encoding.UTF8.GetBytes("{\"manifests\":[{\"digest\":\"" + ManifestDigest +
                        "\",\"platform\":{\"architecture\":\"amd64\",\"os\":\"linux\"}}]}");
                else if (url.EndsWith("/manifests/" + ManifestDigest))
                    body = Encoding.UTF8.GetBytes("{\"layers\":[{\"digest\":\"" + LayerDigest + "\",\"size\":" + Layer.Length + "}]}");
                else if (url.EndsWith("/blobs/" + LayerDigest))
                {
                    if (FailFirst-- > 0)
                        return FailFirst % 2 == 0
                            ? Task.FromResult(new HttpResponseMessage(HttpStatusCode.ServiceUnavailable))
                            : throw new HttpRequestException("The SSL connection could not be established");
                    body = Tamper ? Layer.Reverse().ToArray() : Layer;
                }
                else
                    return Task.FromResult(new HttpResponseMessage(HttpStatusCode.NotFound));
                return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(body) });
            }
        }

        static FakeRegistry Registry(byte[] tar)
        {
            var ms = new MemoryStream();
            using (var gz = new GZipStream(ms, CompressionLevel.Optimal, true)) gz.Write(tar, 0, tar.Length);
            var layer = ms.ToArray();
            string digest;
            using (var sha = SHA256.Create())
                digest = "sha256:" + BitConverter.ToString(sha.ComputeHash(layer)).Replace("-", "").ToLowerInvariant();
            return new FakeRegistry { Layer = layer, LayerDigest = digest };
        }

        [Fact]
        public async Task DownloadsAndUnzips()
        {
            var tar = Encoding.ASCII.GetBytes(new string('t', 5000));
            var reg = Registry(tar);
            var dest = Path.Combine(Path.GetTempPath(), "h2nx-test-" + Guid.NewGuid() + ".tar");
            try
            {
                await RootfsDownload.DebianTrixie(dest, new HttpClient(reg));
                Assert.Equal(tar, File.ReadAllBytes(dest));
            }
            finally { File.Delete(dest); }
        }

        [Fact]
        public async Task RetriesDroppedConnections()
        {
            var tar = Encoding.ASCII.GetBytes(new string('t', 5000));
            var reg = Registry(tar);
            reg.FailFirst = 2;
            var dest = Path.Combine(Path.GetTempPath(), "h2nx-test-" + Guid.NewGuid() + ".tar");
            try
            {
                await RootfsDownload.DebianTrixie(dest, new HttpClient(reg));
                Assert.Equal(tar, File.ReadAllBytes(dest));
            }
            finally { File.Delete(dest); }
        }

        [Fact]
        public async Task TamperedLayerRefused()
        {
            var reg = Registry(Encoding.ASCII.GetBytes(new string('t', 5000)));
            reg.Tamper = true;
            var dest = Path.Combine(Path.GetTempPath(), "h2nx-test-" + Guid.NewGuid() + ".tar");
            await Assert.ThrowsAnyAsync<Exception>(() => RootfsDownload.DebianTrixie(dest, new HttpClient(reg)));
            Assert.False(File.Exists(dest));
        }
    }
}
