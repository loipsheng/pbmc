/*
Copyright (c) 2025 Grabtaxi Holdings Pte Ltd (GRAB), All rights reserved.

Use of this source code is governed by an MIT-style license that can be found in the LICENSE file
*/


/*****************************************************************************************[Main.cc]
 *
 * GPMC -- Copyright (c) 2017-2022, Kenji Hashimoto (Nagoya University, Japan)
 *

GPMC sources are based on Glucose 3.0 and SharpSAT 12.08.1.
We will follow the permissions and copyrights of them.

-----------------------------------------------------------

 * SharpSAT https://sites.google.com/site/marcthurley/sharpsat

MIT License

Copyright (c) 2019 marcthurley

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

-----------------------------------------------------------

 Glucose -- Copyright (c) 2009, Gilles Audemard, Laurent Simon
				CRIL - Univ. Artois, France
				LRI  - Univ. Paris Sud, France

Glucose sources are based on MiniSat (see below
 copyrights). Permissions and copyrights of
Glucose are exactly the same as Minisat on which it is based on. (see below).

---------------

Copyright (c) 2003-2006, Niklas Een, Niklas Sorensson
Copyright (c) 2007-2010, Niklas Sorensson

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute,
sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT
OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 **************************************************************************************************/

#include <errno.h>
#include <chrono>
#include <sys/resource.h>
#include "utils/Output.h"

#include <signal.h>
#include <gmpxx.h>

#include "utils/System.h"
#include "utils/Options.h"
#include "core/Config.h"
#include "core/Counter.h"


using namespace Glucose;
using namespace GPMC;

//=================================================================================================

static rs::Solver *pbcounter; // added for pb

// Terminate by notifying the solver and back out gracefully. This is mainly to have a test-case
// for this feature of the Solver as it may take longer than an immediate call to '_exit()'.
static void SIGINT_interrupt(int signum) {
	if(detailedOutput()) printf("c o\n");
	if(detailedOutput()) printf("c o *** INTERRUPTED by signal %d ***\n", signum);
    else fprintf(stderr, "Interrupted by signal %d\n", signum);
	if(detailedOutput()) printf("c o Elapsed time %.2lf s\n", cpuTime());
	fflush(stdout);
	if (pbcounter != NULL) {
		rs::asynch_interrupt = true; // setting this to true should cause interrupt in rs
	} else {
		_exit(1);
	}
}
// Note that '_exit()' rather than 'exit()' has to be used. The reason is that 'exit()' calls
// destructors and may cause deadlocks if a malloc/free function happens to be running (these
// functions are guarded by locks for multithreaded use).
static void SIGINT_exit(int signum) {
	if(detailedOutput()) printf("c o\n");
	if(detailedOutput()) printf("c o *** INTERRUPTED by signal %d ***\n", signum);
    else fprintf(stderr, "Interrupted by signal %d\n", signum);
	if(detailedOutput()) printf("c o Elapsed time %.2lf s\n", cpuTime());
	fflush(stdout);
	_exit(1); }

static void SetSigAct() {
	signal(SIGINT,  SIGINT_interrupt);  //  2, SIGINT
	// signal(SIGABRT, SIGINT_exit);       //  6, SIGABRT
	signal(SIGSEGV, SIGINT_exit);       // 11, SIGSEGV
	signal(SIGTERM, SIGINT_interrupt);  // 15, SIGTERM
	signal(SIGXCPU, SIGINT_exit);
}
//=================================================================================================
static double peakRSSMegabytes() {
    struct rusage usage;
    if(getrusage(RUSAGE_SELF, &usage) != 0) return -1;
#if defined(__APPLE__)
    return double(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return double(usage.ru_maxrss) / 1024.0;
#endif
}

static void printResult(bool sat, const mpz_class& result) {
	const char* status = sat ? "SATISFIABLE" : "UNSATISFIABLE";
	const mpz_class count = sat ? result : mpz_class(0);
	if (detailedOutput()) {
		cout << "s " << status << "\nc s type mc\nc s exact arb int " << count << '\n';
	} else {
		cout << "Status: " << status << '\n';
		cout << "Number of solutions: " << count << '\n';
	}
}

//=================================================================================================
// Main:
void runPBCSim(PBcounter& S, const string& filename, const Configuration& options,
               std::chrono::steady_clock::time_point start)
{
	// Loading input
	bool solved_at_root = false;
	if (filename.empty()) {
		fprintf(stderr, "Error: no input filename. Use '--help' for help.\n");
		exit((1));
	}
	else {
		if(detailedOutput()) cout << "c o Reading from the file " << filename << " ..." << endl;
		std::ifstream inStream(filename);
		if (inStream) {
			S.load(inStream);
			inStream.close();
		}
		else {
			std::cerr << "Cannot open file:" << filename << std::endl;
			exit(1);
		}
		S.pbins.prepareRows();
		S.pbins.preprocessRows();
		S.pbins.computeVarCoeffScore(S.config.coef_tdscore, S.alternativeCoeffScore);

		solved_at_root = S.pbins.unsat || S.pbins.inferredUnsat;
		if (!solved_at_root) {
			if (S.pbins.vars == 0) {
				S.sat = true;
				S.npmodels = 1;
				solved_at_root = true;
			} else {
				S.setNbVars(S.pbins.vars, true);
				S.copyPBInsPhase();
				solved_at_root = !S.addRows();
			}
		}
	}
    S.progress = PREPROCESSED;
    const bool pool_enabled = isPersistentHeuristic(options.cm.heuristic);
    if(detailedOutput()) {
        printf("c o Branch heuristic      = %s\n", branchHeuristicName(options.cm.heuristic));
        printf("c o Heuristic policy      = %d\n", options.cm.varSelectionHueristics);
        printf("c o Heuristic seed        = %u\n", options.cm.heuristicSeed);
        printf("c o Heuristic pool        = %s\n", pool_enabled ? "on" : "off");
        printf("c o Heuristic TD          = %s\n", S.config.doTD ? "on" : "off");
        printf("c o Heuristic VCIS        = %s\n", S.config.dynamicVCIS != DynamicVCISMode::Off
            ? dynamicVCISName(S.config.dynamicVCIS) : (S.config.useVCIS ? "static" : "off"));
        printf("c o Coefficient phase     = %s\n", S.config.useCoeffPhase ? "on" : "off");
        printf("c o Reading and preprocessing finished.\n");
        printf("c o Elapsed time %.2lf s\nc o\n", cpuTime());
    } else {
        cerr << "[INFO] Solver: PBCSim\n";
        cerr << "[INFO] Branch heuristic: " << branchHeuristicName(options.cm.heuristic) << '\n';
        cerr << "[INFO] Input size: " << S.pbins.root.declared_vars
             << " variables, " << S.pbins.root.rows << " constraints\n";
        cerr << "[INFO] Simplification: " << simplificationNames(S.config, true) << '\n';
        cerr << "[INFO] Disabled simplifications: " << simplificationNames(S.config, false) << '\n';
        cerr << "[INFO] Cache admission max cells (N*M) = " << options.cm.cacheMaxCells << '\n';
        cerr << "[INFO] Cache max insertion age = " << options.cm.cacheMaxAgeInserts << '\n';
    }
    bool success = true;
    if(solved_at_root) {
        if(detailedOutput()) printf("c o Solved by simplification.\n");
    } else {
        if(detailedOutput()) printf("c o Preparing extra variable scores ...\n");
        S.setExtraVarScore();
        if(detailedOutput()) {
            printf("c o Elapsed time %.2lf s\nc o\n", cpuTime());
            printf("c o Counting starts ...\n");
            fflush(stdout);
        }
        pbcounter = static_cast<rs::Solver*>(&S);
        success = S.countModels();
        pbcounter = nullptr;
    }
    const double wall_seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - start).count();
    if(detailedOutput()) {
        printf("c o Tree decomposition    = %s\n", S.td_status.c_str());
        S.printStats();
        printf("c o [Result]\n");
    } else {
        printf("*************************************\n");
        cout << "Input constraints: " << filename << '\n';
    }
    if(success) printResult(S.sat, S.getMC());
    else printf(detailedOutput() ? "s UNKNOWN\n" : "Status: UNKNOWN\n");
    if(!detailedOutput()) {
        S.printSummaryStats(wall_seconds);
        printf("Run time (s): %.6f\n", wall_seconds);
        printf("CPU time (s): %.6f\n", cpuTime());
        const double rss = peakRSSMegabytes();
        if(rss < 0) printf("Peak RSS (MB): N/A\n");
        else printf("Peak RSS (MB): %.3f\n", rss);
        printf("*************************************\n");
    } else {
        printf("c o \nc o PBCSim counting finished.\nc o\n");
        printf("c o CPU time    = %.6f s\n", cpuTime());
        printf("c o Real time   = %.6f s\n", wall_seconds);
    }
    fflush(stdout);
}

int main(int argc, char** argv)
{

	try {
		const auto start = std::chrono::steady_clock::now();

		setUsageHelp("Usage: %s [options] <input-file>\n");

#if defined(__linux__)
		fpu_control_t oldcw, newcw;
		_FPU_GETCW(oldcw); newcw = (oldcw & ~_FPU_EXTENDED) | _FPU_DOUBLE; _FPU_SETCW(newcw);

#endif
		// Extra options:
		//
#ifdef PBCSIM_DIAGNOSTICS
        diagnosticOutput = true;
#else
        IntOption verb("MAIN", "verb", "Summary output (only 1 is supported).", 1, IntRange(1, 1));
#endif
		IntOption    cpu_lim("MAIN", "cpu-lim","Limit on CPU time allowed in seconds.\n", INT32_MAX, IntRange(0, INT32_MAX));
		IntOption    mem_lim("MAIN", "mem-lim","Limit on memory usage in megabytes.\n", INT32_MAX, IntRange(0, INT32_MAX));

		parseOptions(argc, argv, true);
		Configuration config;
        rs::options.verbosity.get() = detailedOutput() ? 1 : 0;
#if defined(__linux__)
        if(detailedOutput()) printf("c o FPU precision set to double for repeatability.\n");
#endif
		string filename = (argc == 1) ? "" : argv[1];

		if(detailedOutput()) {
			printf("c o PBCSim diagnostics\n");
			fflush(stdout);
		}

		// Use signal handlers that forcibly quit until the solver will be able to respond to
		// interrupts:
		SetSigAct();

		// Set limit on CPU-time:
		if (cpu_lim != INT32_MAX){
			rlimit rl;
			getrlimit(RLIMIT_CPU, &rl);
			if (rl.rlim_max == RLIM_INFINITY || (rlim_t)cpu_lim < rl.rlim_max){
				rl.rlim_cur = cpu_lim;
				if (setrlimit(RLIMIT_CPU, &rl) == -1)
					printf("WARNING! Could not set resource limit: CPU-time.\n");
			} }

		// Set limit on virtual memory:
		if (mem_lim != INT32_MAX){
			rlim_t new_mem_lim = (rlim_t)mem_lim * 1024*1024;
			rlimit rl;
			getrlimit(RLIMIT_AS, &rl);
			if (rl.rlim_max == RLIM_INFINITY || new_mem_lim < rl.rlim_max){
				rl.rlim_cur = new_mem_lim;
				if (setrlimit(RLIMIT_AS, &rl) == -1)
					fprintf(stderr, "WARNING! Could not set resource limit: Virtual memory.\n");
			} }

		PBcounter counter(config);
		counter.init();
		runPBCSim(counter, filename, config, start);

		fflush(stdout);
		exit(0);

	} catch (const std::invalid_argument& err) {
		std::cerr << "Error: Invalid argument: " << err.what() << std::endl;
		exit(1);
	} catch (const std::logic_error& err) {
		std::cerr << "Error: Internal consistency error: " << err.what() << std::endl;
		exit(1);
	} catch (OutOfMemoryException&) {
		fprintf(stderr, "Error: INDETERMINATE (out of memory)\n");
		exit(1);
	} catch(std::bad_alloc& err) {
		fprintf(stderr, "Error: INDETERMINATE (bad_alloc exception)\n");
		if(detailedOutput()) printf("c o Elapsed time %.2lf s\n", cpuTime());
		double mem_used = memUsedPeak();
		// if (mem_used != 0)
		// 	printf("c o Memory used = %.2f MB\n", mem_used);
		exit(1);
    }
}
