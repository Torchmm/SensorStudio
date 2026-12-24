#pragma once
#include <slambin/reader.hpp>
#include <atomic>
#include <stdexcept>

namespace studio {
using namespace slambin;
namespace fs = std::filesystem;
using std::string;
using std::to_string;
using std::vector;
using Path = fs::path;
struct Error : std::runtime_error {
    int code;
    string stage, topic, ordinal;
    Error(int c, string s, string why, string name = "", string row = "")
        : std::runtime_error(why), code(c), stage(s), topic(name), ordinal(row) {}
    Json report(string source) const {
        return {{"code", code},
                {"stage", stage},
                {"source", source},
                {"topic", topic},
                {"ordinal", ordinal},
                {"reason", what()},
                {"suggestion", code == 2   ? "检查模板、字段和时间范围"
                               : code == 5 ? "检查输出重名、权限和空间"
                                           : "检查输入完整性、消息定义与编码"}};
    }
};
// Successful checks in wire parsing should not allocate a diagnostic string.
inline void require(bool ok, const char *why) {
    if (!ok)
        throw Error(4, "read", why);
}
inline void require(bool ok, const string &why) {
    if (!ok)
        throw Error(4, "read", why);
}
inline void valid(bool ok, const string &why) {
    if (!ok)
        throw Error(2, "mapping", why);
}
using Cancel = std::function<bool()>;
inline void checkpoint(const Cancel &stop) {
    if (stop && stop())
        throw Error(6, "cancel", "任务已取消");
}
} // namespace studio
