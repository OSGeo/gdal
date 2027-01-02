import os
import re
import sys

sys_header = r"^#include <(\w+)>"

symbols = {
    "std::any ": "any",
    "std::atomic": "atomic",
    "std::lower_bound": "algorithm",
    "std::min": "algorithm",
    "std::max": "algorithm",
    "std::clamp": "algorithm",
    "std::copy": "algorithm",
    "std::count": "algorithm",
    "std::count_if": "algorithm",
    "std::any_of": "algorithm",
    "std::all_of": "algorithm",
    "std::bsearch": "algorithm",
    "std::binary_search": "algorithm",
    "std::equal": "algorithm",
    "std::find": "algorithm",
    "std::find_if": "algorithm",
    "std::find_if_not": "algorithm",
    "std::fill": "algorithm",
    "std::for_each": "algorithm",
    "std::nth_element": "algorithm",
    "std::partition": "algorithm",
    "std::remove": "algorithm",
    "std::replace": "algorithm",
    "std::reverse": "algorithm",
    "std::rotate": "algorithm",
    "std::search": "algorithm",
    "std::set_difference": "algorithm",
    "std::sort": "algorithm",
    "std::array": "array",
    "std::numeric_limits": "limits",
    "std::back_inserter": "iterator",
    "std::begin": "iterator",
    "std::distance": "iterator",
    "std::end(": "iterator",
    "std::input_iterator_tag": "iterator",
    "std::make_move_iterator": "iterator",
    "std::next(": "iterator",
    "std::prev": "iterator",
    "std::isalpha": "cctype",
    "std::isalnum": "cctype",
    "std::isdigit": "cctype",
    "std::isxdigit": "cctype",
    "std::islower": "cctype",
    "std::isspace": "cctype",
    "std::isupper": "cctype",
    "std::tolower": "cctype",
    "std::toupper": "cctype",
    "std::abs": "cmath",
    "std::acos": "cmath",
    "std::asin": "cmath",
    "std::atan": "cmath",
    "std::atan2": "cmath",
    "std::ceil": "cmath",
    "std::cos": "cmath",
    "std::exp": "cmath",
    "std::fabs": "cmath",
    "std::floor": "cmath",
    "std::isnan": "cmath",
    "std::isinf": "cmath",
    "std::isfinite": "cmath",
    "std::log": "cmath",
    "std::log10": "cmath",
    "std::nextafter": "cmath",
    "std::pow": "cmath",
    "std::rint": "cmath",
    "std::round": "cmath",
    "std::sin": "cmath",
    "std::sqrt": "cmath",
    "std::tan": "cmath",
    "PRId64": "cinttypes",
    "PRIu64": "cinttypes",
    "std::deque": "deque",
    "std::function": "functional",
    "std::hash": "functional",
    "std::plus": "functional",
    "std::minus": "functional",
    "std::multiplies": "functional",
    "std::divides": "functional",
    "std::list": "list",
    "std::once_flag": "mutex",
    "std::lock_guard": "mutex",
    "std::mutex": "mutex",
    "std::recursive_mutex": "mutex",
    "std::accumulate": "numeric",
    "std::iota": "numeric",
    "std::reduce": "numeric",
    "std::lcm": "numeric",
    "std::gcd": "numeric",
    "std::optional": "optional",
    "std::set": "set",
    "std::stack": "stack",
    "std::this_thread::sleep_for": "thread",
    "std::thread": "thread",
    "std::tuple": "tuple",
    "std::declval": "utility",
    "std::forward": "utility",
    "std::make_pair": "utility",
    "std::pair": "utility",
    "std::swap": "utility",
    "std::variant": "variant",
    "std::visit": "variant",
    "std::get(": ["tuple", "variant"],
    "std::string_view": "string_view",
    "std::is_base_of": "type_traits",
    "std::is_const": "type_traits",
    "std::is_floating_point": "type_traits",
    "std::is_integral": "type_traits",
    "std::is_pointer": "type_traits",
    "std::is_same": "type_traits",
    "std::is_same_v": "type_traits",
    "std::make_unsigned": "type_traits",
    "INT_MIN": "climits",
    "INT_MAX": "climits",
    "UINT_MIN": "climits",
    "UINT_MAX": "climits",
    "SCHAR_MIN": "climits",
    "SCHAR_MAX": "climits",
    "SHRT_MIN": "climits",
    "SHRT_MAX": "climits",
    "LONG_MIN": "climits",
    "LONG_MAX": "climits",
    "FLT_MIN": "cfloat",
    "FLT_MAX": "cfloat",
    "FLT_EPSILON": "cfloat",
    "DBL_MIN": "cfloat",
    "DBL_MAX": "cfloat",
    "DBL_EPSILON": "cfloat",
}

map_include_to_symbols = {}
for symbol, include in symbols.items():
    if not isinstance(include, list):
        if include not in map_include_to_symbols:
            map_include_to_symbols[include] = set()
        map_include_to_symbols[include].add(symbol)

ERROR_ON_EXTRA_INCLUDE = (
    True if os.environ.get("ERROR_ON_EXTRA_INCLUDE", None) else False
)


def test_header_in_includes(header, includes):

    if isinstance(header, list):
        for header_file in header:
            if header_file in includes:
                return True
        return False
    else:
        return header in includes


def main():
    files = sys.argv[1:]

    errors = False

    for path in files:
        includes = set()
        missing_includes = set()
        symbols_in_file = set()

        with open(path, "r", encoding="utf-8") as file:
            for line in file:
                match = re.search(sys_header, line)
                if match:
                    includes.add(match.group(1))

                if line.startswith("#") and "PRI" in line:
                    continue

                for text, header in symbols.items():
                    pos = line.find(text)
                    if pos >= 0:

                        symbols_in_file.add(text)

                        if not test_header_in_includes(header, includes):
                            pos_c_comment = line.find("/*")
                            pos_cpp_comment = line.find("//")
                            if (pos_c_comment < 0 or pos < pos_c_comment) and (
                                pos_cpp_comment < 0 or pos < pos_cpp_comment
                            ):
                                missing_includes.add(str(header))

        if missing_includes and not (
            (
                missing_includes == set(["climits"])
                or missing_includes == set(["cfloat"])
                or missing_includes == set(["cfloat", "climits"])
            )
            and (
                "cpl_port.h" in path
                or "sse2neon.h" in path
                or "/libcsf/" in path
                or "/libjson/" in path
                or "/libtiff/" in path
                or "/libpng/" in path
                or "/internal_libqhull/" in path
                or "/zlib/" in path
                or "/miramon_common/" in path
                or "swq_parser.cpp" in path
                or "ods_formula_parser.cpp" in path
            )
        ):
            errors = True
            sys.stderr.write(
                f"{path}: missing includes: {', '.join(missing_includes)}\n"
            )

        if ERROR_ON_EXTRA_INCLUDE:
            for include in includes:
                if include in map_include_to_symbols:
                    found = False
                    for symbol in map_include_to_symbols[include]:
                        if symbol in symbols_in_file:
                            found = True
                            break
                    if not found:
                        errors = True
                        sys.stderr.write(
                            f"{path}: include {include} found but it does not seem required\n"
                        )

    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
