// CanoScan 8000F.app: runs app/main.py inside this process, so that the Dock and the menu bar
// show the app's own name and icon instead of Python's.
#include <Python.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int complain(const char* what) {
    fprintf(stderr, "launcher: %s\n", what);
    execl("/usr/bin/osascript", "osascript", "-e",
          "display alert \"CanoScan 8000F\" message \"The installation is incomplete: run "
          "install_app.sh again from the project folder.\" as critical", (char*)NULL);
    return 1;
}

int main(void) {
    const char* home = getenv("HOME");
    char base[PATH_MAX], python[PATH_MAX], script[PATH_MAX], log[PATH_MAX];
    if (!home) return complain("no HOME");
    snprintf(base, sizeof base, "%s/Library/Application Support/CanoScan8000F", home);
    snprintf(python, sizeof python, "%s/venv/bin/python3", base);
    snprintf(script, sizeof script, "%s/app/main.py", base);
    snprintf(log, sizeof log, "%s/errors.log", base);
    if (!isatty(2)) {
        if (!freopen(log, "w", stderr)) return 1;
        setvbuf(stderr, NULL, _IOLBF, 0);
    }
    if (access(python, X_OK) || access(script, R_OK)) return complain("files missing");

    PyConfig config;
    PyConfig_InitPythonConfig(&config);
    config.parse_argv = 0;
    char* argv[] = {script};
    PyStatus st = PyConfig_SetBytesString(&config, &config.executable, python);
    if (!PyStatus_Exception(st)) st = PyConfig_SetBytesString(&config, &config.program_name, python);
    if (!PyStatus_Exception(st)) st = PyConfig_SetBytesArgv(&config, 1, argv);
    if (!PyStatus_Exception(st)) st = PyConfig_SetBytesString(&config, &config.run_filename, script);
    if (!PyStatus_Exception(st)) st = Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if (PyStatus_Exception(st)) return complain(st.err_msg ? st.err_msg : "Python did not start");
    return Py_RunMain();
}
