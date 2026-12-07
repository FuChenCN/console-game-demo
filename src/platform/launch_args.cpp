#include "platform/launch_args.h"

#include <charconv>
#include <string_view>

namespace {

template<typename Number>
bool parseNumber(std::string_view text, Number& out){
    if(text.empty() || text.front() < '0' || text.front() > '9')
        return false;
    const char* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, out);
    return result.ec == std::errc{} && result.ptr == end;
}

}

LaunchOptions parseLaunchArgs(int argc, const char* const* argv,
                               const std::string& envSeed,
                               uint32_t clockSeed){
    LaunchOptions opt;
    opt.seed = clockSeed;          //默认用调用方给的时钟值
    bool seedFromArg = false;

    for(int index = 1; index < argc; index++){
        const std::string key(argv[index]);
        if(key == "--help" || key == "-h"){
            opt.showHelp = true;
            continue;
        }
        if(key != "--seed" && key != "--size"){
            opt.notice = "unknown option " + key;
            continue;
        }
        const std::string_view value = index + 1 < argc ? argv[index + 1] : "";
        if(index + 1 >= argc || value == "-h" || value.substr(0, 2) == "--"){
            opt.notice = "missing value after " + key;
            continue;
        }
        if(key == "--seed"){
            uint32_t parsed = 0;
            if(parseNumber(value, parsed)){
                opt.seed = parsed;
                seedFromArg = true;
            }
            else
                opt.notice = "bad --seed value, using the clock";
        }
        else{
            const size_t split = value.find('x');
            int w = 0;
            int h = 0;
            if(split != std::string_view::npos &&
               parseNumber(value.substr(0, split), w) &&
               parseNumber(value.substr(split + 1), h)){
                opt.mapW = w;
                opt.mapH = h;
                opt.sizeGiven = true;
            }
            else
                opt.notice = "bad --size value, expected WIDTHxHEIGHT";
        }
        index++;                   //已识别选项的值在这里消费掉
    }

    //环境变量是第二优先级:命令行没给种子、且命令行那边没报错时才用。
    //命令行显式写错时不悄悄改用环境变量,免得用户以为用的是自己敲的那个数。
    if(!seedFromArg && opt.notice.empty() && !envSeed.empty()){
        uint32_t parsed = 0;
        if(parseNumber(envSeed, parsed))
            opt.seed = parsed;
        else
            opt.notice = "bad PYS_SEED value, using the clock";
    }
    return opt;
}
