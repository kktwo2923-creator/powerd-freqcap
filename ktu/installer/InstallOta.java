// SPDX-License-Identifier: GPL-3.0-or-later
package top.ktwo.installer;

import java.io.*;
import java.net.*;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.cert.Certificate;
import java.util.*;
import java.util.zip.*;
import javax.net.ssl.HttpsURLConnection;

/** Install-only helper. Neither an Android component nor a boot-time service. */
public final class InstallOta {
    static final String BASE = "https://ktwo.top:8443/ota/";
    static final int MiB = 1024 * 1024, MAX_ZIP = 48 * MiB;
    static final String LEAF = "a1fcf1dd6b524e72590edb23f07b287c642c43c7923b711ddb8468154a83c746";
    static final String ISSUER = "5f80062f076a48b70bfffad8356585b5f4f50a70adf7837b8d21c1e9c69b1415";
    static void need(boolean valid) throws IOException {
        if (!valid) throw new IOException("invalid OTA input");
    }
    static String hex(byte[] b) {
        StringBuilder s = new StringBuilder();
        for (byte v : b) s.append(Integer.toHexString((v & 255) + 256).substring(1));
        return s.toString();
    }
    static String sha(byte[] data) throws Exception {
        return hex(MessageDigest.getInstance("SHA-256").digest(data));
    }
    static String utf(byte[] b) throws Exception {
        return StandardCharsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(b)).toString();
    }
    // The public check endpoint uses a flat object. Reject duplicates, coercion,
    // nested objects and extra data rather than parsing remote text with a shell.
    static final class Flat {
        final String text;
        int i;
        Flat(byte[] b) throws Exception { text = utf(b); }
        void ws() { while (i < text.length() && " \r\n\t".indexOf(text.charAt(i)) >= 0) ++i; }
        char pop() throws IOException { need(i < text.length()); return text.charAt(i++); }
        String string() throws IOException {
            need(pop() == '"'); StringBuilder s = new StringBuilder();
            while (true) {
                char c = pop(); need(c >= 32);
                if (c == '"') return s.toString();
                if (c == '\\') {
                    c = pop();
                    if (c == 'u') {
                        int v = 0;
                        for (int j = 0; j < 4; ++j) {
                            int n = Character.digit(pop(), 16); need(n >= 0); v = v * 16 + n;
                        }
                        c = (char)v;
                    } else {
                        int n = "\"\\/bfnrt".indexOf(c); need(n >= 0);
                        c = "\"\\/\b\f\n\r\t".charAt(n);
                    }
                }
                s.append(c);
            }
        }
        Object scalar() throws IOException {
            if (i < text.length() && text.charAt(i) == '"') return string();
            int a = i;
            while (i < text.length() && " \r\n\t,}".indexOf(text.charAt(i)) < 0) ++i;
            String v = text.substring(a, i);
            if (v.equals("false") || v.equals("true")) return Boolean.valueOf(v);
            if (v.equals("null")) return null;
            need(v.matches("0|[1-9][0-9]{0,9}")); return Long.valueOf(v);
        }
        Map<String,Object> read() throws IOException {
            ws(); need(pop() == '{'); Map<String,Object> map = new HashMap<>();
            while (true) {
                ws(); String key = string(); need(key.length() <= 64 && !map.containsKey(key) && map.size() < 32);
                ws(); need(pop() == ':'); ws(); map.put(key, scalar()); ws();
                char c = pop(); if (c == '}') break; need(c == ',');
            }
            ws(); need(i == text.length()); return map;
        }
    }
    static final class Offer {
        final String version, url, md5, digest;
        final int code, size;
        Offer(byte[] data, int local) throws Exception {
            need(data.length > 0 && data.length <= 65536 && local > 0);
            Map<String,Object> m = new Flat(data).read();
            need("freqcap".equals(m.get("project")) && m.get("versionCode") instanceof Long);
            long n = (Long)m.get("versionCode"); need(n > 0 && n <= Integer.MAX_VALUE);
            code = (int)n;
            need(Boolean.valueOf(n > local).equals(m.get("hasUpdate")));
            version = (String)m.get("versionName");
            need(version != null && version.matches("v[0-9]{1,5}\\.[0-9]{1,5}\\.[0-9]{1,5}"));
            if (n <= local) { size = 0; url = md5 = digest = ""; return; }
            String file = (String)m.get("file");
            need(file != null && file.length() < 150 && file.startsWith("freqcap-module-" + version + "-" + code + "-")
                 && file.matches("[A-Za-z0-9._-]+\\.zip") && !file.contains(".."));
            url = BASE + "dl/freqcap/" + file; need(url.equals(m.get("url")));
            long length = (Long)m.get("size"); need(length > 0 && length <= MAX_ZIP); size = (int)length;
            md5 = (String)m.get("md5"); need(md5 != null && md5.matches("[a-fA-F0-9]{32}"));
            digest = (String)m.get("sha256"); if (m.containsKey("sha256")) need(digest != null && digest.matches("[a-fA-F0-9]{64}"));
        }
        String line(int local) { return code <= local ? "LATEST" : "NEW " + code + " " + version + " " + size; }
    }
    // Keep platform TLS chain and hostname checks. An additional SPKI pin
    // permits renewals through the current intermediate. Never follow a redirect.
    static HttpsURLConnection connect(String url, int readTimeout) throws Exception {
        need(url.startsWith(BASE));
        HttpsURLConnection c = (HttpsURLConnection)new URL(url).openConnection(Proxy.NO_PROXY);
        c.setConnectTimeout(3500); c.setReadTimeout(readTimeout);
        c.setUseCaches(false); c.setInstanceFollowRedirects(false);
        c.setRequestProperty("Accept-Encoding", "identity");
        c.setRequestProperty("Cache-Control", "no-cache");
        c.setRequestProperty("User-Agent", "FreqCap-Installer/1");
        try {
            c.connect(); boolean pin = false;
            for (Certificate cert : c.getServerCertificates()) {
                String h = sha(cert.getPublicKey().getEncoded());
                if (LEAF.equals(h) || ISSUER.equals(h)) pin = true;
            }
            need(pin && c.getResponseCode() == 200 && c.getURL().toString().equals(url));
            String enc = c.getContentEncoding(); need(enc == null || enc.equalsIgnoreCase("identity"));
            return c;
        } catch (Exception e) { c.disconnect(); throw e; }
    }
    static byte[] bounded(InputStream in, int limit) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream(); byte[] b = new byte[4096]; int n;
        while ((n = in.read(b)) != -1) { need(n > 0 && out.size() <= limit - n); out.write(b, 0, n); }
        return out.toByteArray();
    }
    static byte[] request(int local) throws Exception {
        HttpsURLConnection c = connect(BASE + "api/check?project=freqcap&code=" + local, 3800);
        try (InputStream in = c.getInputStream()) { return bounded(in, 65536); }
        finally { c.disconnect(); }
    }
    static void download(InputStream in, File zip, Offer o) throws Exception {
        need(zip.createNewFile());
        MessageDigest md = MessageDigest.getInstance("MD5"), sha = MessageDigest.getInstance("SHA-256");
        byte[] buf = new byte[32768]; int total = 0;
        try (FileOutputStream out = new FileOutputStream(zip)) {
            int k;
            while ((k = in.read(buf)) != -1) {
                need(k > 0 && k <= o.size - total); total += k;
                out.write(buf, 0, k); md.update(buf, 0, k); sha.update(buf, 0, k);
            }
            need(total == o.size && hex(md.digest()).equalsIgnoreCase(o.md5));
            if (o.digest != null) need(hex(sha.digest()).equalsIgnoreCase(o.digest));
        }
    }
    // This protocol deliberately allows only a known, flat set of regular
    // files. Never extract an untrusted pathname, device, symlink or extra hook.
    static final String[] FILES = {
        "ABS-LICENSE", "NOTICE.smart.md", "app/api.sh", "app/freqcap.apk", "app/version",
        "app/version_name", "bin/apkicon", "bin/applabel.dex", "bin/powerd", "customize.sh",
        "games.txt", "install.dex", "module.prop", "powerd.conf", "powerd.sh", "service.sh",
        "uninstall.sh", "updatelog.txt"
    };
    static String prop(String text, String key) throws IOException {
        String prefix = key + "=", value = null;
        for (String line : text.split("\n")) {
            if (line.startsWith(prefix)) { need(value == null); value = line.substring(prefix.length()); }
        }
        need(value != null); return value;
    }
    static String small(File f, int limit) throws Exception {
        try (InputStream in = new FileInputStream(f)) { return utf(bounded(in, limit)); }
    }
    static void extract(File zip, File next, Offer offer) throws Exception {
        need(next.mkdir() && new File(next, "app").mkdir() && new File(next, "bin").mkdir());
        Set<String> allowed = new HashSet<>(Arrays.asList(FILES)); allowed.add("install.sha256");
        Map<String,String> hashes = new TreeMap<>(); long total = 0;
        try (ZipFile z = new ZipFile(zip)) {
            need(z.size() == allowed.size());
            Enumeration<? extends ZipEntry> entries = z.entries(); byte[] b = new byte[32768];
            while (entries.hasMoreElements()) {
                ZipEntry e = entries.nextElement(); String name = e.getName();
                need(!e.isDirectory() && allowed.remove(name));
                long cap = name.equals("app/freqcap.apk") ? 48L * MiB : 6L * MiB;
                need(e.getSize() > 0 && e.getSize() <= cap && (total += e.getSize()) <= 72L * MiB);
                File f = new File(next, name); need(f.createNewFile());
                MessageDigest md = MessageDigest.getInstance("SHA-256"); CRC32 crc = new CRC32();
                try (InputStream in = z.getInputStream(e); FileOutputStream out = new FileOutputStream(f)) {
                    int n; long count = 0;
                    while ((n = in.read(b)) != -1) {
                        need(n > 0 && (count += n) <= e.getSize());
                        crc.update(b, 0, n); md.update(b, 0, n); out.write(b, 0, n);
                    }
                    need(count == e.getSize() && e.getCrc() == crc.getValue());
                }
                if (!name.equals("install.sha256")) hashes.put(name, hex(md.digest()));
            }
        }
        need(allowed.isEmpty());
        StringBuilder manifest = new StringBuilder("FC_INSTALL_V1\n");
        for (Map.Entry<String,String> e : hashes.entrySet())
            manifest.append(e.getValue()).append("  ").append(e.getKey()).append('\n');
        need(manifest.toString().equals(small(new File(next,"install.sha256"),8192)));
        String props = small(new File(next,"module.prop"), 8192);
        need(!props.contains("\r") && !props.contains("\0") && prop(props,"id").equals("powerd_freqcap"));
        need(prop(props,"versionCode").equals(Integer.toString(offer.code)) && prop(props,"version").equals(offer.version));
        String app = small(new File(next,"app/version"), 32).trim();
        need(app.matches("[1-9][0-9]{0,8}") && Integer.parseInt(app) >= 133);
        if (offer.code >= 1500) {
            // From 1.5.0 on, both OTA channels share one version pair.
            need(app.equals(Integer.toString(offer.code)));
            need(small(new File(next,"app/version_name"), 32).trim().equals(offer.version.substring(1)));
        }
        if (app.equals("133")) need(hashes.get("app/freqcap.apk").equals("bbd1f4b14a740403dedc2bddd391653ed9ff6976be1586d7304deb17644c4ff7"));
        try (DataInputStream elf = new DataInputStream(new FileInputStream(new File(next,"bin/powerd")))) {
            byte[] h = new byte[20]; elf.readFully(h);
            need(h[0]==127 && h[1]=='E' && h[2]=='L' && h[3]=='F' && h[4]==2 && h[5]==1 && h[18]==(byte)183 && h[19]==0);
        }
    }
    static void run(String[] args) throws Exception {
        need(args.length == 3 || args.length == 4);
        int local = Integer.parseInt(args[1]); need(local > 0);
        File tmp = new File(args[2]);
        need(tmp.isAbsolute() && tmp.isDirectory() && tmp.getName().startsWith(".fc-ota.") &&
             tmp.getParentFile().getName().equals("powerd_freqcap") && tmp.getCanonicalFile().equals(tmp));
        File meta = new File(tmp, "offer.json");
        if (args.length == 3 && "check".equals(args[0])) {
            byte[] data = request(local); Offer offer = new Offer(data, local);
            if (offer.code > local) {
                need(meta.createNewFile());
                try (FileOutputStream out = new FileOutputStream(meta)) { out.write(data); }
            }
            System.out.println(offer.line(local));
        } else {
            need(args.length == 4 && "stage".equals(args[0]));
            Offer offer;
            try (InputStream in = new FileInputStream(meta)) { offer = new Offer(bounded(in, 65536),local); }
            need(offer.code > local && args[3].equals(Integer.toString(offer.code)));
            long free = tmp.getUsableSpace(); need(free == 0 || free >= offer.size + 84L * MiB);
            File zip = new File(tmp,"upgrade.tmp");
            HttpsURLConnection c = connect(offer.url, 11500);
            try (InputStream in = c.getInputStream()) {
                need(c.getContentLengthLong() < 0 || c.getContentLengthLong() == offer.size);
                download(in, zip, offer);
            } finally { c.disconnect(); }
            extract(zip, new File(tmp,"next"), offer);
            System.out.println("READY");
        }
    }
    public static void main(String[] args) {
        try { run(args); } catch (Exception | LinkageError failure) { System.exit(2); }
    }
    private InstallOta() {}
}
