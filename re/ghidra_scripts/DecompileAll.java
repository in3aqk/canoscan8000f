// Decompila tutte le funzioni del programma e le scrive in <out>/<programma>.c
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.io.*;

public class DecompileAll extends GhidraScript {
    @Override
    public void run() throws Exception {
        String outDir = getScriptArgs().length > 0 ? getScriptArgs()[0] : ".";
        DecompInterface d = new DecompInterface();
        d.openProgram(currentProgram);
        File f = new File(outDir, currentProgram.getName() + ".c");
        try (PrintWriter w = new PrintWriter(new FileWriter(f))) {
            w.println("// imports");
            for (Symbol s : currentProgram.getSymbolTable().getExternalSymbols()) w.println("//   " + s.getName(true));
            for (Function fn : currentProgram.getFunctionManager().getFunctions(true)) {
                DecompileResults r = d.decompileFunction(fn, 120, monitor);
                w.println("\n// ===== " + fn.getName() + " @ " + fn.getEntryPoint());
                if (r != null && r.decompileCompleted()) w.println(r.getDecompiledFunction().getC());
                else w.println("// decompilazione fallita");
            }
        }
        println("scritto " + f);
    }
}
