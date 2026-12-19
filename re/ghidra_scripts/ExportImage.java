// Esporta l'immagine caricata (blocchi di memoria rilocati), le importazioni e le esportazioni in <out>/
import ghidra.app.script.GhidraScript;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
import java.io.*;

public class ExportImage extends GhidraScript {
    @Override
    public void run() throws Exception {
        File dir = new File(getScriptArgs()[0]);
        dir.mkdirs();
        try (PrintWriter w = new PrintWriter(new FileWriter(new File(dir, "blocks.txt")))) {
            for (MemoryBlock b : currentProgram.getMemory().getBlocks()) {
                w.printf("%s %s %d %s %s%n", b.getName().replace(' ', '_'), b.getStart(), b.getSize(),
                         b.isInitialized() ? "init" : "uninit", b.getType());
                if (b.isInitialized() && b.getStart().isMemoryAddress()) {
                    byte[] data = new byte[(int) b.getSize()];
                    b.getBytes(b.getStart(), data);
                    try (FileOutputStream o = new FileOutputStream(new File(dir, b.getStart().toString() + ".bin"))) { o.write(data); }
                }
            }
        }
        try (PrintWriter w = new PrintWriter(new FileWriter(new File(dir, "symbols.txt")))) {
            SymbolTable st = currentProgram.getSymbolTable();
            for (Symbol s : st.getAllSymbols(true)) {
                if (s.isExternal() || s.isExternalEntryPoint() || s.getSymbolType() == SymbolType.FUNCTION)
                    w.printf("%s %s %s %s%n", s.getAddress(), s.getSymbolType(), s.isExternalEntryPoint() ? "export" : (s.isExternal() ? "import" : "-"), s.getName(true));
            }
            for (Reference r : currentProgram.getReferenceManager().getExternalReferences()) {
                w.printf("XREF %s -> %s%n", r.getFromAddress(), ((ExternalReference) r).getExternalLocation().getLabel());
            }
        }
        println("ok");
    }
}
