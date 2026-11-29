// Pre-script: switch off the analyzers that dominate the run time on big arm64 Objective-C binaries.
// (Decompiler Switch Analysis restarts for every non-returning function; Decompiler Parameter ID re-decompiles every function.)
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Program;

public class SetAnalysisOpts extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] off = { "Decompiler Switch Analysis", "Decompiler Parameter ID", "Aggressive Instruction Finder" };
        for (String n : off) {
            try {
                setAnalysisOption(currentProgram, n, "false");
                println("analyzer off: " + n);
            } catch (Exception e) {
                println("analyzer option not set: " + n + " " + e);
            }
        }
    }
}
