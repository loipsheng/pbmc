#ifndef PBMC_OUTPUT_H
#define PBMC_OUTPUT_H

namespace GPMC {
// Shared with TD helpers which do not own a counter configuration.
inline bool diagnosticOutput = false;
inline bool detailedOutput() { return diagnosticOutput; }
}

#endif
