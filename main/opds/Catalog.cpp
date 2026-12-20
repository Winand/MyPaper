#include "Catalog.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace opds {
using View = std::string_view;
static std::string lower(std::string s) {
    for (auto &ch : s) ch = std::tolower((unsigned char)ch);
    return s;
}

std::string origin(const std::string &url) {
    size_t begin = url.find("https://") == 0 ? 8 : url.find("http://") == 0 ? 7 : 0;
    if (!begin || url.size() > 2048 || url.find_first_of("\\#") != url.npos) return {};
    for (unsigned char c : url) if (c <= 32 || c == 127) return {};
    auto host = url.substr(begin, url.find_first_of("/?", begin) - begin);
    if (host.empty() || host.find_first_of("@%") != host.npos) return {};
    return lower(url.substr(0, begin) + host);
}

std::string resolve(const std::string &base, std::string href) {
    href.resize(std::min(href.size(), href.find('#')));
    if (href.empty() || href.size() > 2048) return {};
    if (href.find("//") == 0) href = base.substr(0, base.find(':') + 1) + href;
    if (!origin(href).empty()) return href;
    if (href.find(':') < href.find_first_of("/?")) return {};
    auto root = origin(base);
    if (root.empty()) return {};
    auto path = base.substr(root.size());
    path.resize(std::min(path.size(), path.find('?')));
    if (path.empty()) path = "/";
    if (href[0] == '?') {
        auto result=root+path+href;
        return origin(result).empty() ? "" : result;
    }
    path = href[0] == '/' ? href : path.substr(0, path.rfind('/') + 1) + href;
    const auto q = path.find('?');
    std::string result;
    for (size_t pos = 1; pos <= path.size() && pos <= q;) {
        auto end = std::min(path.find('/',pos), q);
        auto part = path.substr(pos, end-pos);
        if (part == "..") {
            if (!result.empty()) result.resize(result.rfind('/'));
        } else if (part != ".") result += "/" + part;
        if (end == path.npos || end == q) break;
        pos = end + 1;
    }
    result = root + (result.empty() ? "/" : result) + (q == path.npos ? "" : path.substr(q));
    return origin(result).empty() ? "" : result;
}

static std::string decode(View s) {
    std::string out;
    for (size_t i=0; i<s.size(); ++i) {
        if (s[i]!='&') { out += s[i]; continue; }
        auto semi = s.substr(i,14).find(';');
        if (semi == s.npos) { out += '&'; continue; }
        auto key = s.substr(i+1,semi-1);
        if (key=="amp") out+='&';
        else if (key=="quot") out+='"';
        else if (key=="apos") out+='\'';
        else if (key=="lt") out+='<';
        else if (key=="gt") out+='>';
        else if (key.size()>1 && key.front()=='#') {
            bool hex = key[1]=='x';
            auto n = std::strtoul(std::string(key.substr(hex?2:1)).c_str(),nullptr,hex?16:10);
            if (n && n<=0x10ffff && !(n>=0xd800 && n<=0xdfff)) {
                if (n<128) out+=char(n);
                else {
                    if (n>=65536) out+=char(240|(n>>18));
                    if (n>=2048) out+=char((n>=65536?128:224)|((n>>12)&63));
                    out+=char((n>=2048?128:192)|((n>>6)&63));
                    out+=char(128|(n&63));
                }
            }
        } else { out+='&'; continue; }
        i+=semi;
    }
    return out;
}

static std::string clean(std::string s) {
    for (char &c:s) if ((unsigned char)c<32) c=' ';
    auto i=s.find_first_not_of(' ');
    if (i==s.npos) return {};
    return s.substr(i,s.find_last_not_of(' ')-i+1);
}

static std::string extension(std::string type, const std::string &url) {
    type=lower(type.substr(0,type.find(';')));
    if(type=="application/epub+zip") return "epub";
    if(type=="application/x-mobipocket-ebook") return "mobi";
    if(type=="application/x-fictionbook+xml" || type=="application/fb2+xml") return "fb2";
    if(type=="application/fb2+zip" || type=="application/x-zip-compressed-fb2") return "fbz";
    if(type=="text/plain") return "txt";
    if(type=="text/markdown") return "md";
    if(type=="application/vnd.openxmlformats-officedocument.wordprocessingml.document") return "docx";
    auto path=lower(url.substr(0,url.find('?')));
    if(path.size()>=8 && path.compare(path.size()-8,8,".fb2.zip")==0) return "fbz";
    auto ext=path.substr(path.find_last_of("./")+1);
    for(auto v:{"epub","mobi","azw3","azw","fb2","fbz","txt","md","docx","cbz"})
        if(ext==v) return ext;
    return {};
}

std::string Search::expand(View query) const {
    if(query.empty()) return {};
    std::string encoded;
    constexpr char hex[]="0123456789ABCDEF";
    for(unsigned char c:query) {
        if((c<128 && std::isalnum(c)) || View("-._~").find(c)!=View::npos) encoded+=c;
        else { encoded+='%'; encoded+=hex[c>>4]; encoded+=hex[c&15]; }
    }
    std::string result;
    bool found=false;
    View tail=pattern;
    while(!tail.empty()) {
        auto open=tail.find('{');
        result+=tail.substr(0,open);
        if(open==tail.npos) break;
        auto close=tail.find('}',open);
        if(close==tail.npos) return {};
        auto key=tail.substr(open+1,close-open-1);
        bool optional=!key.empty() && key.back()=='?';
        if(optional) key.remove_suffix(1);
        if(key=="searchTerms" || key=="query" || key=="q") { result+=encoded; found=true; }
        else if(key=="startIndex" || key=="startPage") result+="1";
        else if(key=="count") result+="25";
        else if(key=="inputEncoding" || key=="outputEncoding") result+="UTF-8";
        else if(!optional) return {};
        if(result.size()>2048) return {};
        tail.remove_prefix(close+1);
    }
    return found && !origin(result).empty()?result:"";
}

static std::string plain(std::string input) {
    std::string s;
    bool space=false;
    for(size_t i=0;i<input.size();++i) {
        if(input[i]=='<' && i+1<input.size() && (std::isalpha((unsigned char)input[i+1]) || input[i+1]=='/')) {
            auto end=input.find('>',i);
            if(end!=input.npos) { i=end; space=true; continue; }
        }
        if((unsigned char)input[i]<=32) { space=true; continue; }
        if(space && !s.empty()) s+=' ';
        space=false;
        s+=input[i];
    }
    return s;
}

size_t Catalog::memory() const {
    size_t n=sizeof(*this)+title.capacity()+next.capacity()+entries.capacity()*sizeof(Entry);
    n+=first.capacity()+last.capacity()+prev.capacity()+search.description.capacity()+search.pattern.capacity();
    for(const auto &e:entries) {
        n+=e.cover.capacity()+e.language.capacity()+e.summary.capacity()+e.published.capacity();
        n+=e.title.capacity()+e.author.capacity()+e.url.capacity()+e.ext.capacity()+e.id.capacity()
           +e.editions.capacity()*sizeof(Edition);
        for(const auto &v:e.editions) n+=v.url.capacity()+v.ext.capacity()+v.format.capacity();
    }
    return n;
}

// Gutenberg identifies variants as urn:gutenberg:<book number>:<variant>.
// Other catalogs may legitimately contain distinct records with identical titles.
static std::string book_id(std::string id) {
    id=clean(id);
    constexpr View prefix="urn:gutenberg:";
    if(id.compare(0,prefix.size(),prefix)==0) {
        auto p=id.find(':',prefix.size());
        if(p!=id.npos && p>prefix.size() && p+1<id.size() &&
           id.find_first_not_of("0123456789",prefix.size())==p &&
           id.find_first_not_of("0123456789",p+1)==id.npos) id.resize(p);
    }
    return id;
}
static void add_edition(Entry &book,Edition v) {
    for(const auto &known:book.editions) if(known.url==v.url) return;
    if(book.ext.empty() || (book.ext!="epub" && v.ext=="epub")) {
        book.ext=v.ext;
        book.url=v.url;
    }
    book.editions.push_back(std::move(v));
}
static bool append_entry(Catalog &out,Entry item) {
    if(item.book && !item.id.empty()) {
        for(auto &old:out.entries) if(old.book && old.id==item.id) {
            if(old.cover.empty()) old.cover=std::move(item.cover);
            if(old.summary.empty()) old.summary=std::move(item.summary);
            for(auto &v:item.editions) add_edition(old,std::move(v));
            return true;
        }
    }
    if(out.entries.size()>=256) return false;
    out.entries.push_back(std::move(item));
    return true;
}

// Scan a bounded Atom document without constructing a DOM or expanding external entities.
static bool scan(View xml, const std::string &url, Catalog &out, bool description) {
    struct Node { View tag, local; std::string base; };
    std::vector<Node> stack;
    Entry item;
    std::string content;
    out={};
    bool root=false, atom=false, feedLink=false;
    constexpr const char *ws=" \t\r\n";
    auto append=[&](View data,bool raw) {
        if(stack.empty()) return;
        std::string *to=nullptr;
        if(stack.size()>=2 && stack[1].local=="title") to=&out.title;
        if(stack.size()>=3 && stack[1].local=="entry") {
            if(stack[2].local=="title") to=&item.title;
            if(stack[2].local=="summary") to=&item.summary;
            if(stack[2].local=="content") to=&content;
            if(stack[2].local=="language") to=&item.language;
            if(stack[2].local=="published") to=&item.published;
            if(stack.size()==3 && stack[2].local=="id") to=&item.id;
            if(stack.size()==4 && stack[2].local=="author" && stack[3].local=="name") to=&item.author;
        }
        size_t limit=to==&content?4096:to==&item.summary?2048:512;
        if(to && to->size()<limit) {
            size_t n=limit-to->size();
            if(data.size()>n) {
                while(n && (data[n]&0xc0)==0x80) --n;
                data=data.substr(0,n);
            }
            *to+=raw ? std::string(data) : decode(data);
        }
    };
    if(xml.substr(0,3)=="\xef\xbb\xbf") xml.remove_prefix(3);
    while(!xml.empty()) {
        if(xml.front()!='<') {
            auto count=std::min(xml.size(),xml.find('<'));
            if(stack.empty() && xml.substr(0,count).find_first_not_of(ws)!=xml.npos) return false;
            append(xml.substr(0,count),false);
            xml.remove_prefix(count);
            continue;
        }
        bool cdata=xml.substr(0,9)=="<![CDATA[";
        if(cdata || xml.substr(0,4)=="<!--" || xml.substr(0,2)=="<?") {
            View end=cdata?"]]>":xml[1]=='?'?"?>":"-->";
            auto pos=xml.find(end);
            if(pos==xml.npos) return false;
            if(cdata) append(xml.substr(9,pos-9),true);
            xml.remove_prefix(pos+end.size());
            continue;
        }
        xml.remove_prefix(1);
        if(xml.empty() || xml.front()=='!') return false;
        bool close=xml.front()=='/';
        if(close) xml.remove_prefix(1);
        auto len=xml.find_first_of(" \t\r\n/>");
        if(!len || len==xml.npos) return false;
        View tag=xml.substr(0,len), local=tag.substr(tag.rfind(':')+1);
        xml.remove_prefix(len);
        bool single=false;
        uint64_t bytes=0;
        std::string href,rel,type,base=stack.empty()?url:stack.back().base;
        while(true) {
            xml.remove_prefix(std::min(xml.size(),xml.find_first_not_of(ws)));
            if(xml.empty()) return false;
            if(xml.front()=='>') { xml.remove_prefix(1); break; }
            if(close) return false;
            if(xml.substr(0,2)=="/>") { single=true; xml.remove_prefix(2); break; }
            auto n=xml.find_first_of("= \t\r\n");
            if(!n || n==xml.npos) return false;
            auto key=xml.substr(0,n);
            auto eq=xml.find_first_not_of(ws,n);
            if(eq==xml.npos || xml[eq]!='=') return false;
            auto a=xml.find_first_not_of(ws,eq+1);
            if(a==xml.npos || (xml[a]!='"' && xml[a]!='\'')) return false;
            auto b=xml.find(xml[a],a+1);
            if(b==xml.npos) return false;
            auto val=xml.substr(a+1,b-a-1);
            if(key=="xml:base" && val.size()<=2048 && !val.empty()) base=resolve(base,decode(val));
            if(stack.empty() && key.substr(0,6)=="xmlns:" && val=="http://opds-spec.org/2010/catalog") feedLink=true;
            if(stack.empty() && key==(tag==local?"xmlns":"xmlns:"+std::string(tag.substr(0,tag.find(':'))))
                && val=="http://www.w3.org/2005/Atom") atom=true;
            if(description && local=="Url" && key=="template" && val.size()<=2048) href=decode(val);
            if((local=="link" || (description && local=="Url")) && val.size()<=2048) {
                if(key=="length" && !val.empty() && val.size()<19 && val.find_first_not_of("0123456789")==val.npos)
                    bytes=std::strtoull(std::string(val).c_str(),nullptr,10);
                if(key=="href") href=decode(val);
                if(key=="rel") rel=decode(val);
                if(key=="type") type=decode(val);
            }
            xml.remove_prefix(b+1);
        }
        if(!close) {
            if(stack.empty()) {
                if(root || local!=(description?"OpenSearchDescription":"feed")) return false;
                root=true;
            }
            if(stack.size()>=32) return false;
            stack.push_back({tag,local,std::move(base)});
            if(stack.size()==2 && local=="entry") { item={}; content.clear(); }
            if(description && stack.size()==2 && local=="Url" && type.find("application/atom+xml")==0) {
                Search candidate{resolve(stack.back().base,href),{}};
                if(!candidate.expand("test").empty()) out.search=std::move(candidate);
            }
            if(local=="link" && !href.empty()) {
                auto link=resolve(stack.back().base,href);
                bool catalog=type.find("application/atom+xml")==0;
                if(stack.size()==2) {
                    if(rel=="search" && !description) {
                        if(type.find("application/opensearchdescription+xml")==0) out.search.description=link;
                        else if(catalog || type.empty()) {
                            Search candidate{link,{}};
                            if(!candidate.expand("test").empty()) out.search.pattern=link;
                        }
                    }
                    if(link!=url && (catalog || type.empty())) {
                        if(rel=="next") out.next=link;
                        if(rel=="previous" || rel=="prev") out.prev=link;
                        if(rel=="first") out.first=link;
                        if(rel=="last") out.last=link;
                    }
                    if(catalog && type.find("opds")!=type.npos) feedLink=true;
                } else if(stack.size()==3 && stack[1].local=="entry" && !link.empty()) {
                    if(rel=="http://opds-spec.org/image" || rel=="http://opds-spec.org/cover" ||
                       (item.cover.empty() && (rel=="http://opds-spec.org/image/thumbnail" ||
                        rel=="http://opds-spec.org/thumbnail"))) item.cover=link;
                    if(rel=="http://opds-spec.org/acquisition" ||
                       rel=="http://opds-spec.org/acquisition/open-access" ||
                       rel=="https://opds-spec.org/acquisition" ||
                       rel=="https://opds-spec.org/acquisition/open-access") {
                        item.book=true;
                        auto ext=extension(type,link);
                        if(!ext.empty()) {
                            auto path=lower(link.substr(0,link.find('?')));
                            std::string format=ext;
                            Images images=Images::Unknown;
                            if(path.size()>=9 && path.compare(path.size()-9,9,".noimages")==0) images=Images::Without;
                            if(path.size()>=7 && path.compare(path.size()-7,7,".images")==0) images=Images::With;
                            if(path.find(".epub3.")!=path.npos) format="EPUB3";
                            if(path.find(".kf8.")!=path.npos) { format="KF8"; ext="azw3"; }
                            for(auto &ch:format) ch=std::toupper((unsigned char)ch);
                            add_edition(item,{std::move(link),ext,format,images,bytes});
                        }
                    } else if(catalog && item.url.empty() && (rel.empty() || rel=="subsection" ||
                              rel=="alternate" || rel=="collection" || rel=="http://opds-spec.org/featured")) item.url=link;
                }
            }
        }
        if(close || single) {
            if(stack.empty() || stack.back().tag!=tag) return false;
            if(stack.size()==2 && local=="entry") {
                item.title=clean(item.title);
                item.author=clean(item.author);
                item.language=clean(item.language);
                item.published=clean(item.published).substr(0,10);
                if(item.author.empty() && (item.id.find("urn:gutenberg:")==0 || item.id.find("://www.gutenberg.org/ebooks/")!=item.id.npos) && content.size()<160)
                    item.author=plain(content);
                if(item.summary.empty() && content!=item.author) {
                    auto mark=content.find("Summary:");
                    if(mark!=content.npos) {
                        auto start=mark+8;
                        item.summary=content.substr(start,content.find("Reading Level:",start)-start);
                    } else item.summary=std::move(content);
                }
                item.summary=plain(std::move(item.summary));
                if(!item.title.empty() && (!item.url.empty() || item.book)) {
                    item.id=book_id(std::move(item.id));
                    if(!append_entry(out,std::move(item))) return false;
                }
            }
            if(local=="p" && content.size()<4096) content+=' ';
            stack.pop_back();
        }
    }
    if(description) return root && stack.empty() && !out.search.pattern.empty();
    out.title=clean(out.title);
    if(out.search.pattern.empty() && (origin(url)=="https://www.gutenberg.org" || origin(url)=="https://gutenberg.org")
       && (out.search.description.empty() || out.search.description=="https://www.gutenberg.org/catalog/osd-books.xml"))
        out.search.pattern=origin(url)+"/ebooks/search.opds/?query={searchTerms}";
    if((origin(url)=="https://www.gutenberg.org" || origin(url)=="https://gutenberg.org") &&
       out.entries.size()==1 && out.entries.front().title=="No records found." && !out.entries.front().book)
        out.entries.clear();
    return root && atom && stack.empty() && !out.title.empty() && (feedLink || !out.entries.empty());
}

bool parse(View xml,const std::string &url,Catalog &out) { return scan(xml,url,out,false); }
bool parse_description(View xml,const std::string &url,Search &search) {
    Catalog out;
    if(!scan(xml,url,out,true)) return false;
    search=std::move(out.search);
    return true;
}

std::string filename(const Entry &entry) {
    auto s=clean(entry.title);
    for(char &c:s) if(View("\\/:*?\"<>|").find(c)!=View::npos) c='_';
    if(s.size()>128) {
        size_t n=128;
        while(n && (s[n]&0xc0)==0x80) --n;
        s.resize(n);
    }
    if(s.empty() || s.front()=='.') s.insert(0,"_");
    return s+"."+entry.ext;
}
}
