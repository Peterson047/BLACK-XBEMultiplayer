// Decompiles the functions at the addresses given as script arguments, and
// lists who calls each one. Headless use (see tools/ghidra/decompile.sh):
//   analyzeHeadless out/ghidra/proj black -process black.exe -noanalysis \
//     -scriptPath tools/ghidra -postScript Decompile.java 0x001AB2F0 ...
//@category Coop
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;

public class Decompile extends GhidraScript {
    @Override
    public void run() throws Exception {
        DecompInterface decompiler = new DecompInterface();
        decompiler.openProgram(currentProgram);
        for (String arg : getScriptArgs()) {
            Address address = toAddr(Long.decode(arg));
            Function function = getFunctionContaining(address);
            println("==== " + arg + " " + (function == null ? "no function" : function.getName()));
            if (function == null) continue;
            StringBuilder callers = new StringBuilder();
            for (Reference ref : getReferencesTo(function.getEntryPoint())) {
                Function from = getFunctionContaining(ref.getFromAddress());
                callers.append(" ").append(ref.getFromAddress()).append(from == null ? "" : "(" + from.getName() + ")");
            }
            println("callers:" + callers);
            DecompileResults result = decompiler.decompileFunction(function, 60, monitor);
            println(result.decompileCompleted() ? result.getDecompiledFunction().getC() : "decompile failed");
        }
    }
}
