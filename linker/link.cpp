#include "Linker.hpp"
#include "Version.hpp"
#include<iostream>
int main(int argc,char** argv){
    tkyl::Options options;bool output=false;
    try{
        for(int i=1;i<argc;++i){const std::string arg=argv[i];
            if(arg=="-v"||arg=="--version"){std::cout<<"TKY linker "<<tkyl::linkerVersion<<" (TKYO v1/v2, TKY v1, TKYL v1)\n";return 0;}
            if(arg=="--help"||arg=="-h"){std::cout<<"Usage: tkld [--absolute|--segmented] [--flatten] [-l|-lb|-lj] [-c|--config script] [-o output.tky] [--map] [--max bytes] input.tkyo ...\nDefault: structured segmented output, with DS=SS.\n-l/-lb print binary TKYL layout; -lj prints JSON; --map is human-readable (stderr when combined with -l).\n";return 0;}
            if(arg=="--flatten"){options.flatten=true;continue;}
            if(arg=="--absolute"){options.segmented=false;continue;}
            if(arg=="--segmented"){options.segmented=true;continue;}
            if(arg=="-l"||arg=="-lb"||arg=="-lj"){options.listLayout=true;
                options.layoutFormat=arg=="-lj"?tkyl::LayoutFormat::Json:tkyl::LayoutFormat::Binary;continue;}
            if(arg=="--map"){options.map=true;continue;}
            if(arg=="-o"||arg=="-c"||arg=="--config"||arg=="--max"){
                tkyo::require(i+1<argc,"missing argument for "+arg);const std::string value=argv[++i];
                if(arg=="-o"){tkyo::require(!output,"output specified twice");options.output=value;output=true;}
                else if(arg=="--max"){size_t parsed=0;options.maximumSize=std::stoull(value,&parsed,0);tkyo::require(parsed==value.size(),"invalid size limit");}
                else{tkyo::require(options.config.empty(),"config specified twice");options.config=value;}continue;
            }
            tkyo::require(arg.empty()||arg[0]!='-',"unknown option: "+arg);options.inputs.push_back(arg);
        }
        std::string layout;auto bytes=tkyl::link(options,options.listLayout?&layout:nullptr);
        tkyo::writeFile(options.output,bytes);if(options.listLayout)tkyl::writeLayoutOutput(layout,options.layoutFormat);return 0;
    }catch(const std::exception& e){std::cerr<<"Link failed: "<<e.what()<<'\n';return 1;}
}
