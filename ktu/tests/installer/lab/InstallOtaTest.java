package top.ktwo.installer;
import java.io.*;
import java.nio.file.*;
import java.nio.charset.StandardCharsets;
import java.security.*;
import java.util.zip.*;
import static top.ktwo.installer.InstallOta.*;

public class InstallOtaTest {
    static int count;
    interface Action {void run() throws Exception;}
    static void rejects(Action a) throws Exception {
        try { a.run(); } catch(Exception e) { ++count; return; }
        throw new AssertionError("invalid input accepted: " + count);
    }
    static byte[] bytes(String s){return s.getBytes(StandardCharsets.UTF_8);}
    static String manifest;
    static void bad(String a, String b) throws Exception {
        String attack=manifest.replace(a,b);assert !attack.equals(manifest);
        rejects(()->new Offer(bytes(attack),1416));
    }
    static File dir(String n){return new File("scratch/"+n);}
    static void rejectZip(String target,String replace,Offer offer) throws Exception {
        Path bad=dir("bad.zip").toPath();
        try(ZipFile z=new ZipFile("module.zip"); ZipOutputStream out=new ZipOutputStream(Files.newOutputStream(bad))){
            out.setLevel(1);
            java.util.Enumeration<? extends ZipEntry> entries=z.entries();
            while(entries.hasMoreElements()){
                ZipEntry e=entries.nextElement();String name=e.getName(); boolean match=name.equals(target);
                if(match && replace.equals("drop"))continue;
                out.putNextEntry(new ZipEntry(match && replace.equals("path") ? "../escape" : name));
                if(match && replace.equals("changed"))out.write(bytes("changed\n"));
                else try(InputStream in=z.getInputStream(e)){byte[] buf=new byte[65536];int n;while((n=in.read(buf))>0)out.write(buf,0,n);}
                out.closeEntry();
            }
        }
        rejects(()->extract(bad.toFile(),dir("reject"+count),offer));
        assert !dir("escape").exists();
        Files.walk(dir("reject"+ (count-1)).toPath()).sorted(java.util.Comparator.reverseOrder()).forEach(p->p.toFile().delete());
        Files.delete(bad);
    }
    // Simulate a mixed-version bundle with an otherwise correct inner file manifest.
    static void rejectMixed(String name, String value, Offer offer) throws Exception {
        Path bad = dir("mixed.zip").toPath();
        try (ZipFile z = new ZipFile("module.zip"); ZipOutputStream out = new ZipOutputStream(Files.newOutputStream(bad))) {
            out.setLevel(1);
            String previous = sha(bounded(z.getInputStream(z.getEntry(name)), 32));
            String updated = sha(bytes(value));
            java.util.Enumeration<? extends ZipEntry> entries = z.entries();
            while (entries.hasMoreElements()) {
                ZipEntry e = entries.nextElement();
                out.putNextEntry(new ZipEntry(e.getName()));
                try (InputStream in = z.getInputStream(e)) {
                    if (e.getName().equals(name)) out.write(bytes(value));
                    else if (e.getName().equals("install.sha256")) {
                        String manifest = utf(bounded(in,8192));
                        assert manifest.contains(previous + "  " + name + "\n");
                        out.write(bytes(manifest.replace(previous, updated)));
                    } else {
                        byte[] buf = new byte[65536]; int n;
                        while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                    }
                }
                out.closeEntry();
            }
        }
        File dest = dir("mixed" + count);
        rejects(() -> extract(bad.toFile(), dest, offer));
        assert new File(dest, "install.sha256").isFile();
        Files.delete(bad);
    }
    public static void main(String[] a) throws Exception {
        assert new File("scratch").mkdir();
        byte[] real=Files.readAllBytes(Paths.get("lab/reply.json"));
        assert new Offer(real,1415).line(1415).equals("NEW 1416 v1.4.10 9232313");
        String unchanged=utf(real).replace("\"hasUpdate\": true","\"hasUpdate\": false");
        assert new Offer(bytes(unchanged),1416).line(1416).equals("LATEST");
        assert new Offer(bytes(unchanged),1501).line(1501).equals("LATEST");
        byte[] zip=Files.readAllBytes(Paths.get("module.zip"));
        String md=hex(MessageDigest.getInstance("MD5").digest(zip)), digest=sha(zip);
        manifest=utf(real).replace("1416","1501").replace("1.4.10","1.5.1").replace("-App133.zip","-App1501.zip").replace("9232313",""+zip.length).replace("63ffee506c7462c994e9f8e06888e87f",md);
        Offer o=new Offer(bytes(manifest),1416); assert o.code==1501;
        assert new Offer(bytes(manifest),1500).line(1500).startsWith("NEW 1501 v1.5.1 ");
        bad("ktwo.top","attacker.invalid");bad("https:","http:");bad("/dl/freqcap/","/dl/other/");bad("-App1501.zip","-../123.zip");
        bad("\"freqcap\"","\"freqcap_app\"");bad("\"versionCode\": 1501","\"versionCode\": \"1501\"");bad("\"versionCode\": 1501","\"versionCode\": 1416");
        bad("v1.5.1","v1.5.1;id");bad("\"size\": "+zip.length,"\"size\": 999999999");bad("\"size\": "+zip.length,"\"size\": -1");
        bad("\"hasUpdate\": true","\"hasUpdate\": false");bad("\"hasUpdate\": true","\"hasUpdate\": true,\"hasUpdate\":true");
        bad(md,"not-a-hash");bad("}","} suffix");
        rejects(()->new Offer(new byte[65537],1416));
        rejects(()->download(new ByteArrayInputStream(zip,0,zip.length-1),dir("short"),o));
        rejects(()->download(new ByteArrayInputStream(zip),dir("wrong"),new Offer(bytes(manifest.replace(md,"00000000000000000000000000000000")),1416)));
        String withSha=manifest.replace("}",",\"sha256\":\""+digest+"\"}");
        rejects(()->download(new ByteArrayInputStream(zip),dir("mismatch"),new Offer(bytes(withSha.replace(digest,(digest.startsWith("0") ? "1" : "0")+digest.substring(1))),1416)));
        download(new ByteArrayInputStream(zip),dir("ok"),new Offer(bytes(withSha),1416));
        extract(dir("ok"),dir("next"),o);
        assert small(dir("next/app/version"),32).trim().equals("1501");
        assert prop(small(dir("next/module.prop"),8192),"name").equals("动态智能限频");
        try (ZipFile source = new ZipFile("module.zip"); InputStream s = source.getInputStream(source.getEntry("app/freqcap.apk"))) {
            assert sha(Files.readAllBytes(dir("next/app/freqcap.apk").toPath())).equals(sha(bounded(s,48*MiB)));
        }
        rejects(()->extract(dir("ok"),dir("conflict"),new Offer(bytes(manifest.replace("1501","1502")),1416)));
        rejectZip("service.sh","changed",o);rejectZip("module.prop","drop",o);rejectZip("service.sh","path",o);
        rejectMixed("app/version", "1500\n", o);
        rejectMixed("app/version_name", "1.5.0\n", o);
        assert count>=24;
        System.out.println("JVM_OK live-fixture 1416, release 1501, signed-App bundle accepted; invalid inputs rejected="+count);
    }
}
