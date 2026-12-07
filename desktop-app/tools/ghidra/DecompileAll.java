// Ghidra headless post-script: decompile every function in parallel and write
// the pseudo-C grouped by C++ namespace/class (as recovered from RTTI/demangling).
// args: <output dir>
//@category reMarkablyLocal

import ghidra.app.decompiler.*;
import ghidra.app.decompiler.parallel.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import ghidra.util.task.TaskMonitor;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;

public class DecompileAll extends GhidraScript {

    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        Path out = Paths.get(args.length > 0 ? args[0] : "decompiled");
        Files.createDirectories(out);

        List<Function> funcs = new ArrayList<>();
        for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
            if (!f.isThunk() && !f.isExternal()) funcs.add(f);
        }
        println("Decompiling " + funcs.size() + " functions");

        ConcurrentHashMap<String, StringBuffer> byNs = new ConcurrentHashMap<>();

        DecompileConfigurer cfg = d -> {
            DecompileOptions o = new DecompileOptions();
            o.grabFromProgram(currentProgram);
            d.setOptions(o);
            d.toggleCCode(true);
            d.toggleSyntaxTree(false);
            d.setSimplificationStyle("decompile");
        };

        ParallelDecompiler.decompileFunctions(new DecompilerCallback<Void>(currentProgram, cfg) {
            @Override
            public Void process(DecompileResults r, TaskMonitor m) {
                Function f = r.getFunction();
                String ns = namespaceKey(f);
                StringBuilder sb = new StringBuilder();
                sb.append("\n// ").append(f.getEntryPoint()).append("  ").append(f.getName(true)).append('\n');
                if (r.decompileCompleted() && r.getDecompiledFunction() != null) {
                    sb.append(r.getDecompiledFunction().getC());
                } else {
                    sb.append("// decompilation failed: ").append(r.getErrorMessage()).append('\n');
                }
                byNs.computeIfAbsent(ns, k -> new StringBuffer()).append(sb);
                return null;
            }
        }, funcs, monitor);

        // write: one file per class/namespace; global functions chunked by address
        int written = 0;
        for (Map.Entry<String, StringBuffer> e : byNs.entrySet()) {
            Path p = out.resolve(e.getKey() + ".c");
            Files.createDirectories(p.getParent());
            Files.writeString(p, e.getValue(), StandardCharsets.UTF_8);
            written++;
        }
        println("Wrote " + written + " files to " + out);
    }

    private static String sanitize(String s) {
        String r = s.replaceAll("[<>:\"/\\\\|?*,\\s`'&]", "_");
        if (r.length() > 120) r = r.substring(0, 100) + "_" + Integer.toHexString(s.hashCode());
        return r;
    }

    private String namespaceKey(Function f) {
        Namespace ns = f.getParentNamespace();
        if (ns == null || ns.isGlobal()) {
            long a = f.getEntryPoint().getOffset();
            return "_global/" + String.format("%08x", a & ~0xFFFFL);
        }
        List<String> parts = new ArrayList<>();
        for (Namespace n = ns; n != null && !n.isGlobal(); n = n.getParentNamespace()) parts.add(0, sanitize(n.getName()));
        return String.join("/", parts);
    }
}
