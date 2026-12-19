// Stampa il disassemblato delle funzioni il cui nome contiene uno dei filtri passati (separati da virgola)
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import java.io.*;

public class DumpAsm extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        String[] filt = a[0].split(",");
        File f = new File(a[1]);
        try (PrintWriter w = new PrintWriter(new FileWriter(f))) {
            for (Function fn : currentProgram.getFunctionManager().getFunctions(true)) {
                boolean ok = false;
                for (String s : filt) if (fn.getName().contains(s)) ok = true;
                if (!ok) continue;
                w.println("\n===== " + fn.getName() + " @ " + fn.getEntryPoint());
                for (Instruction i : currentProgram.getListing().getInstructions(fn.getBody(), true))
                    w.println(i.getAddress() + "  " + i);
            }
        }
    }
}
