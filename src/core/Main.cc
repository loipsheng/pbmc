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
#include <zlib.h>
#include <gmpxx.h>
#include <mpfr/mpreal.h>

#include "utils/System.h"
#include "utils/ParseUtils.h"
#include "utils/Options.h"
#include "core/Dimacs.h"
#include "core/Config.h"
#include "preprocessor/Preprocessor.h"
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
static mpfr::mpreal Log10(const mpz_class& num) {
  assert(num >= 0);
  if (num == 0) {
    return -std::numeric_limits<double>::infinity();
  }
  mpfr::mpreal num1(num.get_mpz_t());
  return mpfr::log10(num1);
}
static void PrintLog10(const mpz_class& num) {
  cout<<"c s log10-estimate "<<Log10(num)<<endl;
}
static void PrintLog10(const mpfr::mpreal& num) {
  cout<<"c s log10-estimate "<<mpfr::log10(num)<<endl;
}
static const char* modeName(Mode mode) {
    switch(mode) {
    case MC: return "mc";
    case WMC: return "wmc";
    case PMC: return "pmc";
    case WPMC: return "wpmc";
    }
    return "unknown";
}

static const char* resultLabel(Mode mode) {
    switch(mode) {
    case MC: return "Number of solutions";
    case WMC: return "Weighted model count";
    case PMC: return "Number of projected solutions";
    case WPMC: return "Weighted projected model count";
    }
    return "Count";
}

static double peakRSSMegabytes() {
    struct rusage usage;
    if(getrusage(RUSAGE_SELF, &usage) != 0) return -1;
#if defined(__APPLE__)
    return double(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return double(usage.ru_maxrss) / 1024.0;
#endif
}

static void printMode(Mode mode) {
	switch(mode) {
	case MC:	printf("c s type mc\n");break;
	case WMC:	printf("c s type wmc\n");break;
	case PMC:	printf("c s type pmc\n");break;
	case WPMC:	printf("c s type wpmc\n");break;
	}
}
static void printResult(bool sat, Mode mode, const mpz_class& result) {
    if(!detailedOutput()) {
        cout << "Status: " << (sat ? "SATISFIABLE" : "UNSATISFIABLE") << '\n';
        if(outputVerbosity == 0) cout << "Counting mode: " << modeName(mode) << '\n';
        cout << resultLabel(mode) << ": " << (sat ? result : mpz_class(0)) << '\n';
        return;
    }

	printf("s %s\n", sat ? "SATISFIABLE" : "UNSATISFIABLE");
	printMode(mode);
	if(!sat) {
		printf("c s exact arb int 0\n");
		printf("c s log10-estimate -inf\n");
	} else {
		cout << "c s exact arb int " << result << endl;
		cout.precision(15);
		PrintLog10(result);
	}
}
static void printResult(bool sat, Mode mode, const mpfr::mpreal& result) {
    if(!detailedOutput()) {
        const auto saved_precision = cout.precision();
        cout.precision(mpfr::bits2digits(mpfr::mpreal::get_default_prec()));
        cout << "Status: " << (sat ? "SATISFIABLE" : "UNSATISFIABLE") << '\n';
        if(outputVerbosity == 0) cout << "Counting mode: " << modeName(mode) << '\n';
        cout << resultLabel(mode) << ": " << (sat ? result : mpfr::mpreal(0)) << '\n';
        cout.precision(saved_precision);
        return;
    }

	printf("s %s\n", sat ? "SATISFIABLE" : "UNSATISFIABLE");
	printMode(mode);
	if(!sat) {
		printf("c s exact double prec-sci 0\n");
		printf("c s log10-estimate -inf\n");
	} else {
		int precision = mpfr::bits2digits(mpfr::mpreal::get_default_prec());
		cout.precision(precision);
		if(precision > 15) {
			cout << "c o precision " << precision << endl;
			cout << "c s exact double prec-sci " <<  result << endl;
		} else {
			cout << "c s exact double prec-sci " <<  result << endl;
		}
		cout.precision(15);
		PrintLog10(result);
	}
}


template <class T_data>
static void doDNNF(PBcounter<T_data>& S) {
#ifdef DEBUG
    if(detailedOutput()) {
	printf("c o Elapsed time %.2f s\nc o\n", cpuTime()); fflush(stdout);
	cout << "c o Model counting from d-DNNF" << endl;
	T_data result = S.mcDDNNF();

	// For Debug.
	printResult(S.sat, S.config.mode, result);
    }
#endif
	if(S.config.nnf_outfile != "NULL") {
		if(detailedOutput()) { printf("c o Elapsed time %.2f s\nc o\n", cpuTime()); fflush(stdout); }
		S.writeNNF();
	}
}

//=================================================================================================
// Main:
template <class T_data>
void main_pbmc(PBcounter<T_data>& S, const string& filename, const Configuration& options,
               std::chrono::steady_clock::time_point start)
{
	// Loading input
	bool infeasible_or_error = false;
	if (filename.empty()) {
		fprintf(stderr, "Error: no input filename. Use '--help' for help.\n");
		exit((1));
	}
	else {
		if(detailedOutput()) cout << "c o Reading from the file " << filename << " ..." << endl;
		// interrupting the parsing here to use PBInstance to load and renumber before passing to rs::solver parse
		std::ifstream inStream(filename);
		if (inStream) {
			S.load(inStream);
			inStream.close();
		}
		else {
			std::cerr << "Cannot open file:" << filename << std::endl;
			exit(1);
		}
		infeasible_or_error = S.pbins.unsat;
		S.pbins.renumberVar(); // renumbering variables in constraints to put projection set variables first.
		S.pbins.makeRenumberedCoeffPositive(); // making all coefficients positive
		
		bool preprocess = true; // temp flag, to integrate into options
		if (preprocess) {
			S.pbins.simplifyRenumberedConstraint(); // preprocessing
			if (S.pbins.inferredUnsat) {
				infeasible_or_error = true;
			}
		}
		S.pbins.computeVarCoeffScore(S.config.coef_tdscore, S.alternativeCoeffScore);

		if (!infeasible_or_error) {
			if (S.pbins.vars == 0) {
				S.sat = true;
				S.npmodels = 1;
				infeasible_or_error = true;
			} else {
				S.setNbVars(S.pbins.vars, true);
				S.copyPBInsNPVar();
				S.copyPBInsPhase();
				infeasible_or_error = !S.addRows();
			}
		}
	}
    S.progress = PREPROCESSED;
    if(detailedOutput()) {
        printf("c o Reading and preprocessing finished.\n");
        printf("c o Elapsed time %.2lf s\nc o\n", cpuTime());
    }
    if(S.config.verbosity == 1) {
        cerr << "[INFO] Counting mode: " << modeName(S.config.mode) << '\n';
        cerr << "[INFO] Branch heuristic: " << branchHeuristicName(options.cm.heuristic);
        if(options.cm.heuristic != BranchHeuristic::Legacy)
            cerr << " (seed=" << options.cm.heuristicSeed
                 << ", fallback=" << (options.cm.heuristicFallbackDom ? "dom" : "legacy") << ")";
        cerr << "; legacy vs=" << options.cm.varSelectionHueristics
             << ", VCIS=" << (S.config.dynamicVCIS != DynamicVCISMode::Off
                 ? dynamicVCISName(S.config.dynamicVCIS) : (S.config.useVCIS ? "on" : "off"))
             << ", coefficient phase=" << (S.config.useCoeffPhase ? "on" : "off") << '\n';
        cerr << "[INFO] Input size: " << S.pbins.root.declared_vars
             << " variables, " << S.pbins.root.rows << " constraints\n";
        if(S.config.vs_infile != "NULL")
            cerr << "[INFO] External variable scores: " << S.config.vs_infile << '\n';
        cerr << "[INFO] Simplification: " << (S.config.simplify() ? "enabled" : "disabled")
             << " (LP backend: " << S.lpBackendName() << ")\n";
        if(S.config.mode == MC && !S.config.ddnnf)
            cerr << "[INFO] Disabled simplifications: " << disabledSimplificationNames(S.config) << '\n';
        const char* cache = options.cm.cacheMode == CacheMode::RESIDUAL ? "residual" :
                            (options.cm.cacheMode == CacheMode::BYPASS ? "bypass" : "legacy");
        cerr << "[INFO] Cache mode: " << cache << " (limit " << options.cm.cachesize << " MB)";
        if(options.cm.cacheMode == CacheMode::RESIDUAL)
            cerr << "; key order="
                 << (options.cm.cacheKeySingleSort ? "single-sort" : "two-sort");
        cerr << '\n';
    }
    const bool done = infeasible_or_error;
    bool success = true;
    if(done) {
        if(S.config.verbosity == 1) cerr << "[INFO] Tree decomposition: " << S.td_status << '\n';
        if(detailedOutput()) printf("c o Solved by simplification.\n");
    } else {
        if(detailedOutput()) printf("c o Preparing extra variable scores ...\n");
        S.setExtraVarScore();
        if(S.config.verbosity == 1) cerr << "[INFO] Tree decomposition: " << S.td_status << '\n';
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
        S.printStats();
        printf("c o [Result]\n");
    } else if(S.config.verbosity == 1) {
        printf("*************************************\n");
        cout << "Input constraints: " << filename << '\n';
    }
    if(success) printResult(S.sat, S.config.mode, S.getMC());
    else printf(detailedOutput() ? "s UNKNOWN\n" : "Status: UNKNOWN\n");
    if(success && S.config.ddnnf) doDNNF(S);
    if(S.config.verbosity == 1) {
        S.printSummaryStats(wall_seconds);
        printf("Run time (s): %.6f\n", wall_seconds);
        printf("CPU time (s): %.6f\n", cpuTime());
        const double rss = peakRSSMegabytes();
        if(rss < 0) printf("Peak RSS (MB): N/A\n");
        else printf("Peak RSS (MB): %.3f\n", rss);
        printf("*************************************\n");
    } else if(detailedOutput()) {
        printf("c o \nc o PBMC Counting finished.\nc o\n");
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
		// setUsageHelp("c USAGE: %s [options] <input-file> <result-output-file>\n\n  where input may be either in plain or gzipped DIMACS.\n");

#if defined(__linux__)
		fpu_control_t oldcw, newcw;
		_FPU_GETCW(oldcw); newcw = (oldcw & ~_FPU_EXTENDED) | _FPU_DOUBLE; _FPU_SETCW(newcw);

#endif
		// Extra options:
		//
		IntOption    verb("MAIN", "verb",   "Output level (0=result only, 1=summary, 2=legacy detailed).", 1, IntRange(0, 2));
		IntOption    cpu_lim("MAIN", "cpu-lim","Limit on CPU time allowed in seconds.\n", INT32_MAX, IntRange(0, INT32_MAX));
		IntOption    mem_lim("MAIN", "mem-lim","Limit on memory usage in megabytes.\n", INT32_MAX, IntRange(0, INT32_MAX));

		parseOptions(argc, argv, true);
		Configuration config;
        config.cntr.verbosity = verb;
        outputVerbosity = verb;
        rs::options.verbosity.get() = detailedOutput() ? 1 : 0;
#if defined(__linux__)
        if(detailedOutput()) printf("c o FPU precision set to double for repeatability.\n");
#endif
		string filename = (argc == 1) ? "" : argv[1];
		if(!config.cntr.ablation.empty() &&
				(config.cntr.mode != MC || config.cntr.ddnnf)) {
			std::cerr << "Error: -ablation currently supports only exact MC "
					<< "(-mode=0 with -no-ddnnf)." << std::endl;
			return 2;
		}

		if(detailedOutput()) {
			printf("c o "GPMC_VERSION"\n");
			switch(config.cntr.mode) {
			  case MC:		printf("c o Mode: Model Counting\n"); break;
			  case WMC:	printf("c o Mode: Weighted Model Counting\n"); break;
			  case PMC:	printf("c o Mode: Projected Model Counting\n"); break;
			  case WPMC:	printf("c o Mode: Weighted Projected Model Counting\n"); break;
			}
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
					printf("c o WARNING! Could not set resource limit: Virtual memory.\n");
			} }

		if(config.cntr.mode == MC || config.cntr.mode == PMC || config.cntr.natw) {
			PBcounter<mpz_class> S(config);
			S.init();
			main_pbmc(S, filename, config, start);
		} else {
			if(config.cntr.precision > 15)
				mpfr::mpreal::set_default_prec(mpfr::digits2bits(config.cntr.precision));

			PBcounter<mpfr::mpreal> S(config);
			S.init();
			main_pbmc(S, filename, config, start);
		}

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
