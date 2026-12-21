#ifndef TKY_LINKER_HPP
#define TKY_LINKER_HPP
#include "Script.hpp"
#include "Layout.hpp"
namespace tkyl {
struct Options {
    std::vector<std::string> inputs;
    std::string config, output = "out.tky";
    bool flatten = false, map = false, segmented = true, listLayout = false;
    LayoutFormat layoutFormat = LayoutFormat::Binary;
    uint64_t maximumSize = UINT32_MAX;
};
tkyo::Bytes link(const Options& options, std::string* layoutOutput = nullptr);
// Link already-decoded/validated objects without subprocesses or temporary files.
tkyo::Bytes linkObjects(std::vector<tkyo::ObjectFile> objects, const Options& options, std::string* layoutOutput = nullptr);
}
#endif
