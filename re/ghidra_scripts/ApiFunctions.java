// Crea le funzioni dell'API pubblica (theShlbDispatchTable) e della init CFM, poi le decompila in <out>
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.app.cmd.function.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
import java.io.*;

public class ApiFunctions extends GhidraScript {
    @Override
    public void run() throws Exception {
        long[] entries = new long[29];
        Address tbl = toAddr(0x10029a7cL + 4);
        for (int i = 0; i < 29; i++) {
            long tv = getInt(tbl.add(4 * i)) & 0xffffffffL;
            entries[i] = getInt(toAddr(tv)) & 0xffffffffL;
        }
        long init = 0x1001b430L;
        FunctionManager fm = currentProgram.getFunctionManager();
        java.util.List<Long> all = new java.util.ArrayList<>();
        for (long e : entries) all.add(e);
        all.add(init);
        for (long e : all) {
            Address a = toAddr(e);
            Function f = fm.getFunctionContaining(a);
            if (f != null && !f.getEntryPoint().equals(a)) {
                // spezza la funzione che la ingloba
                f.getBody(); removeFunction(f);
                createFunction(f.getEntryPoint(), null);
            }
            if (fm.getFunctionAt(a) == null) { disassemble(a); createFunction(a, null); }
        }
        // ricrea i corpi
        for (long e : all) { Function f = fm.getFunctionAt(toAddr(e)); if (f != null) new CreateFunctionCmd(null, f.getEntryPoint(), null, ghidra.program.model.symbol.SourceType.ANALYSIS, false, true).applyTo(currentProgram); }
        DecompInterface d = new DecompInterface();
        d.openProgram(currentProgram);
        try (PrintWriter w = new PrintWriter(new FileWriter(new File(getScriptArgs()[0])))) {
            for (int i = 0; i <= 29; i++) {
                long e = i < 29 ? entries[i] : init;
                Function f = fm.getFunctionAt(toAddr(e));
                w.println("\n// ===== API[" + (i < 29 ? i : "init") + "] " + (f == null ? "?" : f.getName()) + " @ " + Long.toHexString(e));
                if (f == null) continue;
                DecompileResults r = d.decompileFunction(f, 120, monitor);
                w.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// fallita");
            }
        }
    }
}
