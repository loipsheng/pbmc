#include "pbsim.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include "roundingsat/globals.hpp"

namespace fs = std::filesystem;

namespace {

struct Summary {
	size_t simplified = 0, unchanged = 0, unsat = 0, direct = 0, failed = 0;
};

bool inside(const fs::path& root, const fs::path& target) {
	const auto path = fs::weakly_canonical(fs::absolute(target));
	return std::mismatch(root.begin(), root.end(), path.begin(), path.end()).first == root.end();
}

PBSim::Status process(const fs::path& source, const fs::path& target) {
	std::ifstream input(source, std::ios::binary);
	if (!input) throw std::runtime_error("cannot open input");
	input.exceptions(std::ios::badbit);
	const auto result = PBSim::preprocess(input);
	if (!target.parent_path().empty()) fs::create_directories(target.parent_path());
	if (fs::is_symlink(target) || (fs::exists(target) &&
			(!fs::is_regular_file(target) || fs::hard_link_count(target) > 1 || fs::equivalent(source, target))))
		throw std::runtime_error("unsafe output path: " + target.string());
	std::ofstream output(target, std::ios::binary);
	if (!output) throw std::runtime_error("cannot write " + target.string());
	output.exceptions(std::ios::badbit | std::ios::failbit);
	switch (result.status) {
	case PBSim::Status::Unchanged:
		input.clear();
		input.seekg(0);
		output << input.rdbuf();
		break;
	case PBSim::Status::Simplified:
		output << "* #variable= " << result.variables << " #constraint= " << result.rows.size() << '\n';
		for (const auto& row : result.rows) output << row.getOpbString() << '\n';
		break;
	case PBSim::Status::Unsat:
	case PBSim::Status::DirectCount:
		output << "# known_count " << result.count << '\n';
		break;
	}
	output.close();
	return result.status;
}

int usage(int code) {
	std::cerr << "Usage: PBSim [-output PATH] INPUT\n"
	          << "  SB-LP, SC-LP and RIR-LP use continuous LP relaxation.\n"
	          << "  INPUT is one OPB file or a directory (recursive *.opb).\n"
	          << "  Default output: INPUT.preprocessed\n";
	return code;
}

int run(int argc, char** argv) {
	fs::path input, output;
	for (int i = 1; i < argc; ++i) {
		std::string arg = argv[i];
		if (arg == "-help" || arg == "--help") return usage(0);
		if (arg == "-output" || arg.rfind("-output=", 0) == 0) {
			if (!output.empty() || (arg == "-output" && i + 1 == argc)) return usage(2);
			output = arg == "-output" ? argv[++i] : arg.substr(8);
			if (output.empty()) return usage(2);
		} else if (arg.empty() || arg.front() == '-' || !input.empty()) return usage(2);
		else input = arg;
	}
	if (!fs::is_regular_file(input) && !fs::is_directory(input)) return usage(2);
	if (output.empty()) {
		if (input.filename().empty()) input = input.parent_path();
		output = input.string() + ".preprocessed";
	}
	const auto root = fs::canonical(input);
	const bool batch = fs::is_directory(root);
	if (inside(root, output) || (fs::exists(output) && fs::equivalent(root, output))) {
		std::cerr << "PBSim: output must be separate from the input\n";
		return 2;
	}

	rs::options.verbosity.get() = 0;
	const auto start = std::chrono::steady_clock::now();
	Summary summary;
	auto visit = [&](const fs::path& source, const fs::path& target) {
		try {
			if (batch && inside(root, target)) throw std::runtime_error("output inside input tree");
			switch (process(source, target)) {
			case PBSim::Status::Simplified: ++summary.simplified; break;
			case PBSim::Status::Unchanged: ++summary.unchanged; break;
			case PBSim::Status::Unsat: ++summary.unsat; break;
			case PBSim::Status::DirectCount: ++summary.direct; break;
			}
		} catch (const std::exception& e) {
			++summary.failed;
			std::cerr << "PBSim: " << source << ": " << e.what() << '\n';
		}
	};
	if (batch) {
		for (const auto& entry : fs::recursive_directory_iterator(root)) {
			if (entry.is_regular_file() && entry.path().extension() == ".opb")
				visit(entry.path(), output / entry.path().lexically_relative(root));
		}
	} else visit(root, output);
	const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
	std::cerr << "PBSim: simplified " << summary.simplified << ", unchanged " << summary.unchanged
	          << ", unsat " << summary.unsat << ", direct_count " << summary.direct
	          << ", failed " << summary.failed << "\nPBSim: preprocessing_time " << elapsed.count() << " s\n";
	return summary.failed ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
	try {
		return run(argc, argv);
	} catch (const std::exception& e) {
		std::cerr << "PBSim: " << e.what() << '\n';
		return 1;
	}
}
