#pragma once

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace terminal {
enum class Tone { normal, heading, muted, positive, negative, warning };

class Panel {
    std::ostream& out_;
    bool color_=false;
    std::size_t width_=78;

    static const char* escape(Tone tone){
        switch(tone){
            case Tone::heading:return "\x1b[96;1m";
            case Tone::muted:return "\x1b[90m";
            case Tone::positive:return "\x1b[92m";
            case Tone::negative:return "\x1b[91m";
            case Tone::warning:return "\x1b[93m";
            default:return "\x1b[0m";
        }
    }
    static std::string cell(std::string value,std::size_t width,bool right){
        const auto pad=width>value.size()?width-value.size():0;
        return right?std::string(pad,' ')+value:value+std::string(pad,' ');
    }
public:
    explicit Panel(std::ostream& output=std::cout):out_(output){
        if(&output!=&std::cout)return;
        const HANDLE handle=GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode=0;
        if(handle==nullptr||handle==INVALID_HANDLE_VALUE||!GetConsoleMode(handle,&mode))return;
        CONSOLE_SCREEN_BUFFER_INFO size{};
        if(GetConsoleScreenBufferInfo(handle,&size)){
            const int visible=size.srWindow.Right-size.srWindow.Left+1;
            width_=static_cast<std::size_t>(std::clamp(visible-1,24,78));
        }
        if(!std::getenv("NO_COLOR"))color_=SetConsoleMode(handle,mode|ENABLE_VIRTUAL_TERMINAL_PROCESSING)!=0;
    }
    std::size_t width()const{return width_;}
    void text(std::string_view value,Tone tone=Tone::normal){
        if(color_&&tone!=Tone::normal)out_<<escape(tone);
        out_<<value;
        if(color_&&tone!=Tone::normal)out_<<"\x1b[0m";
    }
    void rule(){text(std::string(width_,'-'),Tone::muted);out_<<'\n';}
    void line(const std::string& value,Tone tone=Tone::normal){
        const std::size_t available=width_-2;
        std::size_t start=0;
        while(start<value.size()){
            const auto remaining=value.size()-start;
            std::size_t count=std::min(available,remaining);
            if(count<remaining){const auto split=value.rfind(' ',start+count);if(split!=std::string::npos&&split>start)count=split-start;}
            out_<<"  ";text(std::string_view(value).substr(start,count),tone);out_<<'\n';
            start+=count;while(start<value.size()&&value[start]==' ')++start;
        }
        if(value.empty())out_<<'\n';
    }
    void title(const std::string& title,const std::string& subtitle={}){
        out_<<'\n';rule();line(title,Tone::heading);if(!subtitle.empty())line(subtitle);rule();
    }
    void section(const std::string& title){line(title,Tone::heading);}
    void pair(const std::string& first,const std::string& second,Tone first_tone=Tone::normal,Tone second_tone=Tone::normal){
        const auto left=(width_-4)/2;
        if(first.size()<=left&&second.size()<=width_-4-left){
            out_<<"  ";text(cell(first,left,false),first_tone);out_<<"  ";text(second,second_tone);out_<<'\n';
        }else{line(first,first_tone);line(second,second_tone);}
    }
    static Tone value_tone(std::string_view value){
        if(value=="CONSIDER ENTRY"||value=="BUY"||value=="ENTRY"||value=="PASS CHECK"||value.starts_with('+'))return Tone::positive;
        if(value=="SELL"||value=="PASS"||value=="RISK HALTED"||value.starts_with('-'))return Tone::negative;
        if(value=="WAIT"||value=="HOLD"||value=="N/A")return Tone::warning;
        return Tone::normal;
    }
    void table(const std::vector<std::string>& headers,const std::vector<std::vector<std::string>>& rows){
        if(headers.empty())return;
        std::vector<std::size_t> widths;for(const auto& header:headers)widths.push_back(header.size());
        for(const auto& row:rows)for(std::size_t i=0;i<std::min(row.size(),widths.size());++i)widths[i]=std::max(widths[i],row[i].size());
        std::size_t total=2*widths.size();for(const auto value:widths)total+=value;
        if(total>width_){
            for(const auto& row:rows){std::string compact;for(std::size_t i=0;i<std::min(row.size(),headers.size());++i){if(i)compact+=" | "+headers[i]+" ";compact+=row[i];}line(compact);}
            return;
        }
        const auto print=[&](const std::vector<std::string>& row,bool header){
            out_<<"  ";
            for(std::size_t i=0;i<widths.size();++i){if(i)out_<<"  ";const auto value=i<row.size()?row[i]:std::string{};text(cell(value,widths[i],i!=0),header?Tone::muted:value_tone(value));}
            out_<<'\n';
        };
        print(headers,true);for(const auto& row:rows)print(row,false);
    }
};
}
