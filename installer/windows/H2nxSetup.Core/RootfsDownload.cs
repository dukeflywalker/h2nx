using System;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Runtime.Serialization;
using System.Runtime.Serialization.Json;
using System.Security.Cryptography;
using System.Text;
using System.Threading.Tasks;

#pragma warning disable 0649 // filled in by DataContractJsonSerializer
namespace H2nxSetup.Core
{
    /// <summary>Debian trixie (slim) for the setup's own WSL distribution: the one
    /// layer of Docker Hub's official debian:trixie-slim image (linux/amd64),
    /// checked against its sha256 and unzipped into a .tar for `wsl --import`.</summary>
    public static class RootfsDownload
    {
        const string Registry = "https://registry-1.docker.io/v2/library/debian";
        const string TokenUrl = "https://auth.docker.io/token?service=registry.docker.io&scope=repository:library/debian:pull";
        static readonly string[] Accept =
        {
            "application/vnd.oci.image.index.v1+json",
            "application/vnd.docker.distribution.manifest.list.v2+json",
            "application/vnd.oci.image.manifest.v1+json",
            "application/vnd.docker.distribution.manifest.v2+json",
        };

        /// <summary>Waits between tries (tests set it to no wait).</summary>
        public static Func<int, Task> Delay = ms => Task.Delay(ms);
        static readonly int[] Waits = { 2000, 5000, 15000 };

        [DataContract] class Platform
        {
            [DataMember(Name = "os")] public string Os;
            [DataMember(Name = "architecture")] public string Architecture;
        }

        [DataContract] class Desc
        {
            [DataMember(Name = "digest")] public string Digest;
            [DataMember(Name = "platform")] public Platform Platform;
        }

        [DataContract] class Doc
        {
            [DataMember(Name = "manifests")] public Desc[] Manifests;
            [DataMember(Name = "layers")] public Desc[] Layers;
        }

        [DataContract] class Token
        {
            [DataMember(Name = "token")] public string Value;
        }

        static T Json<T>(string s)
        {
            using (var ms = new MemoryStream(Encoding.UTF8.GetBytes(s)))
                return (T)new DataContractJsonSerializer(typeof(T)).ReadObject(ms);
        }

        /// <summary>An HttpClient for DebianTrixie: redirects are followed here, so the
        /// registry's token is never sent on to its download servers.</summary>
        public static HttpClient NewClient()
        {
            var c = new HttpClient(new HttpClientHandler { AllowAutoRedirect = false });
            c.Timeout = TimeSpan.FromMinutes(10);
            c.DefaultRequestHeaders.UserAgent.ParseAdd("h2nx-setup");
            return c;
        }

        public static string PickAmd64(string indexJson)
        {
            var m = (Json<Doc>(indexJson).Manifests ?? new Desc[0]).FirstOrDefault(d =>
                d.Platform != null && d.Platform.Os == "linux" && d.Platform.Architecture == "amd64");
            if (m == null) throw new InvalidDataException("Docker Hub's debian image has no linux/amd64 variant");
            return m.Digest;
        }

        static async Task<HttpResponseMessage> Get(HttpClient http, string url, string token)
        {
            var host = new Uri(url).Host;
            for (int hop = 0; hop < 6; hop++)
            {
                var req = new HttpRequestMessage(HttpMethod.Get, url);
                foreach (var a in Accept) req.Headers.Accept.ParseAdd(a);
                if (token != null && new Uri(url).Host == host)
                    req.Headers.Authorization = new AuthenticationHeaderValue("Bearer", token);
                var resp = await http.SendAsync(req, HttpCompletionOption.ResponseHeadersRead);
                var code = (int)resp.StatusCode;
                if (code >= 300 && code < 400 && resp.Headers.Location != null)
                {
                    url = new Uri(new Uri(url), resp.Headers.Location).ToString();
                    resp.Dispose();
                    continue;
                }
                if (!resp.IsSuccessStatusCode)
                {
                    resp.Dispose();
                    throw new HttpRequestException(string.Format("{0} answered {1}", new Uri(url).Host, code));
                }
                return resp;
            }
            throw new HttpRequestException("too many redirects from " + host);
        }

        /// <summary>Tries `work` up to four times: home connections drop now and then.</summary>
        static async Task<T> Retry<T>(Func<Task<T>> work)
        {
            for (int i = 0; ; i++)
            {
                try { return await work(); }
                catch (Exception e) when (i < Waits.Length &&
                    (e is HttpRequestException || e is IOException || e is TaskCanceledException || e is WebException))
                {
                    await Delay(Waits[i]);
                }
            }
        }

        static Task<string> GetString(HttpClient http, string url, string token)
        {
            return Retry(async () =>
            {
                using (var r = await Get(http, url, token)) return await r.Content.ReadAsStringAsync();
            });
        }

        static string Sha256(string path)
        {
            using (var sha = SHA256.Create())
            using (var f = File.OpenRead(path))
                return "sha256:" + BitConverter.ToString(sha.ComputeHash(f)).Replace("-", "").ToLowerInvariant();
        }

        public static async Task<string> DebianTrixie(string destTar, HttpClient http)
        {
            var token = Json<Token>(await GetString(http, TokenUrl, null)).Value;
            var docJson = await GetString(http, Registry + "/manifests/trixie-slim", token);
            var doc = Json<Doc>(docJson);
            if (doc.Manifests != null)
                doc = Json<Doc>(await GetString(http, Registry + "/manifests/" + PickAmd64(docJson), token));
            if (doc.Layers == null || doc.Layers.Length != 1)
                throw new InvalidDataException("Docker Hub's debian:trixie-slim is no longer one layer");
            var layer = doc.Layers[0].Digest;
            var gz = destTar + ".gz.part";
            var part = destTar + ".part";
            try
            {
                await Retry(async () =>
                {
                    using (var r = await Get(http, Registry + "/blobs/" + layer, token))
                    using (var body = await r.Content.ReadAsStreamAsync())
                    using (var f = File.Create(gz))
                        await body.CopyToAsync(f);
                    if (Sha256(gz) != layer)
                        throw new IOException("the Debian download was damaged (its sha256 doesn't match)");
                    return true;
                });
                using (var input = File.OpenRead(gz))
                using (var unzip = new GZipStream(input, CompressionMode.Decompress))
                using (var output = File.Create(part))
                    await unzip.CopyToAsync(output);
                if (File.Exists(destTar)) File.Delete(destTar);
                File.Move(part, destTar);
                return layer;
            }
            finally
            {
                if (File.Exists(gz)) File.Delete(gz);
                if (File.Exists(part)) File.Delete(part);
            }
        }
    }
}
