// Lists the defined strings that match the regular expressions given as
// arguments, with the functions that reference each one.
//   tools/ghidra/strings.sh '(?i)door' '(?i)objective'
//@category Coop
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.DataIterator;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Reference;
import java.util.regex.Pattern;

public class Strings extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        Pattern[] patterns = new Pattern[args.length];
        for (int i = 0; i < args.length; i++) patterns[i] = Pattern.compile(args[i]);
        DataIterator it = currentProgram.getListing().getDefinedData(true);
        while (it.hasNext() && !monitor.isCancelled()) {
            Data data = it.next();
            if (!data.hasStringValue()) continue;
            String value = String.valueOf(data.getValue());
            boolean hit = false;
            for (Pattern p : patterns) hit |= p.matcher(value).find();
            if (!hit) continue;
            StringBuilder refs = new StringBuilder();
            for (Reference ref : getReferencesTo(data.getAddress())) {
                Function f = getFunctionContaining(ref.getFromAddress());
                refs.append(" ").append(f == null ? ref.getFromAddress().toString() : f.getName());
            }
            println("STR " + data.getAddress() + " \"" + value + "\" <-" + refs);
        }
    }
}
