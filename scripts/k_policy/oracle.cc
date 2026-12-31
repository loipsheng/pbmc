// Small, independent exhaustive counter. Each row arrives as rhs, then
// signed coefficients in variable order, with negations already expanded.
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

int main() {
    using Int = __int128_t;
    std::string name;
    int n, m;
    while (std::cin >> name >> n >> m) {
        if (n < 0 || n > 20 || m < 0) return 2;
        std::vector<std::vector<Int>> coeff(n, std::vector<Int>(m));
        std::vector<Int> gap(m);
        for (int r = 0; r < m; ++r) {
            std::int64_t value;
            if (!(std::cin >> value)) return 3;
            gap[r] = value;
            for (int j = 0; j < n; ++j) {
                if (!(std::cin >> value)) return 3;
                coeff[j][r] = value;
            }
        }
        int count = 0;
        for (unsigned i = 0; i < (1u << n); ++i) {
            if (i) {
                const int j = __builtin_ctz(i);
                const int sign = ((i ^ (i >> 1)) >> j) & 1 ? -1 : 1;
                for (int r = 0; r < m; ++r) gap[r] += sign * coeff[j][r];
            }
            bool sat = true;
            for (auto v : gap) {
                if (v > 0) { sat = false; break; }
            }
            count += sat;
        }
        std::cout << name << ' ' << count << '\n';
    }
}
