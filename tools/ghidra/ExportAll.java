// Decompiles every function of the BLACK image into one text file, with the
// callers and callees of each one, so the whole game can be searched with grep.
//   tools/ghidra/export_all.sh            (writes out/ghidra/decomp/all.c)
// Each function starts with a line "//==== sub_XXXXXXXX <entry> size=<bytes>",
// then "// callers: ..." and "// callees: ...", then the pseudo-C.
//@category Coop
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileOptions;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.decompiler.parallel.DecompileConfigurer;
import ghidra.app.decompiler.parallel.DecompilerCallback;
import ghidra.app.decompiler.parallel.ParallelDecompiler;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Program;
import ghidra.program.model.symbol.Reference;
import ghidra.util.task.TaskMonitor;
import java.io.File;
import java.io.PrintWriter;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;
import java.util.TreeMap;

public class ExportAll extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        File out = new File(args.length > 0 ? args[0] : "out/ghidra/decomp/all.c");
        out.getParentFile().mkdirs();
        List<Function> functions = new ArrayList<>();
        for (Function f : currentProgram.getFunctionManager().getFunctions(true)) functions.add(f);
        println("functions: " + functions.size());

        DecompileConfigurer configurer = new DecompileConfigurer() {
            @Override
            public void configure(DecompInterface d) {
                DecompileOptions options = new DecompileOptions();
                options.grabFromProgram(currentProgram);
                d.setOptions(options);
                d.toggleCCode(true);
                d.toggleSyntaxTree(false);
                d.setSimplificationStyle("decompile");
            }
        };
        final Program program = currentProgram;
        DecompilerCallback<String[]> callback = new DecompilerCallback<String[]>(program, configurer) {
            @Override
            public String[] process(DecompileResults results, TaskMonitor m) throws Exception {
                Function f = results.getFunction();
                StringBuilder head = new StringBuilder();
                head.append("//==== ").append(f.getName()).append(" ").append(f.getEntryPoint())
                    .append(" size=").append(f.getBody().getNumAddresses()).append("\n");
                StringBuilder callers = new StringBuilder("// callers:");
                int n = 0;
                for (Reference ref : program.getReferenceManager().getReferencesTo(f.getEntryPoint())) {
                    Function from = program.getFunctionManager().getFunctionContaining(ref.getFromAddress());
                    callers.append(" ").append(ref.getFromAddress());
                    if (from != null) callers.append("(").append(from.getName()).append(")");
                    if (++n >= 60) { callers.append(" ..."); break; }
                }
                head.append(callers).append("\n");
                StringBuilder callees = new StringBuilder("// callees:");
                Set<Function> called = f.getCalledFunctions(m);
                for (Function c : called) callees.append(" ").append(c.getName());
                head.append(callees).append("\n");
                String body = results.decompileCompleted() && results.getDecompiledFunction() != null
                    ? results.getDecompiledFunction().getC() : "// decompile failed: " + results.getErrorMessage() + "\n";
                return new String[] { f.getEntryPoint().toString(), head + body + "\n" };
            }
        };
        callback.setTimeout(90);
        List<String[]> results = ParallelDecompiler.decompileFunctions(callback, functions, monitor);
        callback.dispose();
        TreeMap<String, String> sorted = new TreeMap<>();
        for (String[] r : results) if (r != null) sorted.put(r[0], r[1]);
        try (PrintWriter w = new PrintWriter(out, "UTF-8")) {
            for (String text : sorted.values()) w.print(text);
        }
        println("wrote " + sorted.size() + " functions to " + out.getAbsolutePath());
    }
}
