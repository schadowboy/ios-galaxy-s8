// Decompile every function of the current program into <outdir>/<name>.c and a function list <outdir>/functions.txt.
// args: outdir [maxTotalSeconds] [perFunctionSeconds]
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
import java.io.*;

public class DecompAll extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        String outdir = a[0];
        long maxTotal = a.length > 1 ? Long.parseLong(a[1]) : 2400;
        int perFn = a.length > 2 ? Integer.parseInt(a[2]) : 20;
        new File(outdir).mkdirs();
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        PrintWriter fl = new PrintWriter(new BufferedWriter(new FileWriter(outdir + "/functions.txt")));
        PrintWriter c = new PrintWriter(new BufferedWriter(new FileWriter(outdir + "/decomp.c")));
        long t0 = System.currentTimeMillis();
        int total = 0, ok = 0, fail = 0;
        boolean truncated = false;
        FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
        while (it.hasNext()) {
            Function f = it.next();
            total++;
            fl.println(f.getEntryPoint() + "\t" + f.getBody().getNumAddresses() + "\t" + f.getName(true));
            if (monitor.isCancelled()) break;
            if ((System.currentTimeMillis() - t0) / 1000 > maxTotal) { truncated = true; continue; }
            if (f.isThunk() || f.isExternal()) continue;
            try {
                DecompileResults r = di.decompileFunction(f, perFn, monitor);
                if (r.decompileCompleted()) {
                    c.println("// ==== " + f.getName(true) + " @ " + f.getEntryPoint());
                    c.println(r.getDecompiledFunction().getC());
                    ok++;
                } else {
                    fail++;
                }
            } catch (Exception e) {
                fail++;
            }
        }
        fl.close();
        c.close();
        PrintWriter st = new PrintWriter(new FileWriter(outdir + "/STATUS.txt"));
        st.println("functions=" + total + " decompiled=" + ok + " failed=" + fail + " truncated=" + truncated
                + " seconds=" + (System.currentTimeMillis() - t0) / 1000);
        st.close();
        println("DecompAll: functions=" + total + " decompiled=" + ok + " failed=" + fail + " truncated=" + truncated);
    }
}
