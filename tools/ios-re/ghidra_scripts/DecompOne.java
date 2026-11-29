// Print the C for one function. arg: symbol name (exact, then substring) or hex address.
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
import ghidra.program.model.symbol.*;
import java.util.*;
import java.io.*;

public class DecompOne extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        String key = a[0];
        final PrintWriter out = new PrintWriter(new FileWriter(a.length > 1 ? a[1] : "/dev/stdout"));
        List<Function> hits = new ArrayList<>();
        FunctionManager fm = currentProgram.getFunctionManager();
        if (key.matches("(0x)?[0-9a-fA-F]{5,}")) {
            Address ad = toAddr(key.startsWith("0x") ? key : "0x" + key);
            Function f = fm.getFunctionContaining(ad);
            if (f != null) hits.add(f);
        } else {
            SymbolIterator si = currentProgram.getSymbolTable().getSymbols(key);
            while (si.hasNext()) {
                Symbol s = si.next();
                Function f = fm.getFunctionAt(s.getAddress());
                if (f != null && !hits.contains(f)) hits.add(f);
            }
            if (hits.isEmpty()) {
                String lk = key.toLowerCase();
                FunctionIterator it = fm.getFunctions(true);
                while (it.hasNext() && hits.size() < 20) {
                    Function f = it.next();
                    if (f.getName(true).toLowerCase().contains(lk)) hits.add(f);
                }
            }
        }
        if (hits.isEmpty()) { out.println("NO MATCH for " + key); out.close(); return; }
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        int n = 0;
        for (Function f : hits) {
            if (n++ >= 5) { out.println("// ... " + (hits.size() - 5) + " more matches: "); for (Function g : hits.subList(5, hits.size())) out.println("//   " + g.getName(true) + " @ " + g.getEntryPoint()); break; }
            DecompileResults r = di.decompileFunction(f, 120, monitor);
            out.println("// ==== " + f.getName(true) + " @ " + f.getEntryPoint());
            if (r.decompileCompleted()) out.println(r.getDecompiledFunction().getC());
            else out.println("// decompile failed: " + r.getErrorMessage());
        }
        out.close();
    }
}
