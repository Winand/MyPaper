// Host test: c++ -std=c++17 -I main tools/test_opds.cpp main/opds/Catalog.cpp
#include "opds/Catalog.h"
#include <cassert>
#include <fstream>
#include <iostream>
using namespace opds;
int main(int argc,char **argv) {
    const std::string base="https://books.example/opds/root?old=1";
    assert(origin("https://books.example@bad.example/").empty());
    assert(origin("file:///etc/passwd").empty());
    assert(resolve(base,"?page=2")=="https://books.example/opds/root?page=2");
    assert(resolve(base,"../get/9")=="https://books.example/get/9");
    assert(resolve(base,"//files.example/book")=="https://files.example/book");
    assert(resolve(base,"javascript:bad").empty());
    const std::string start=R"(<a:feed xmlns:a="http://www.w3.org/2005/Atom"><a:title>Test</a:title>)";
    const std::string entry=R"(<a:entry xml:base="../get/"><a:title>中文&#xB7;A &amp; B</a:title>
        <a:author><a:name><![CDATA[A <B>]]></a:name></a:author>
        <a:link type='application/pdf' rel='http://opds-spec.org/acquisition' href='1.pdf'/>
        <a:link type='application/epub+zip' href='2?a=b&amp;c=d' rel='http://opds-spec.org/acquisition/open-access'/>
        </a:entry>)";
    Catalog c;
    assert(parse(start+entry+"<a:link rel='next' href='?page=3'/></a:feed>",base,c));
    assert(c.entries.size()==1 && c.entries[0].title=="中文·A & B" && c.entries[0].author=="A <B>");
    assert(c.entries[0].ext=="epub" && c.entries[0].url=="https://books.example/get/2?a=b&c=d");
    assert(c.next=="https://books.example/opds/root?page=3");
    for (const auto &attrs : {"type='application/fb2+zip' href='get/1'",
                              "type='application/x-zip-compressed-fb2' href='get/2'",
                              "type='application/zip' href='book.FB2.ZIP?download=1'",
                              "type='application/octet-stream' href='book.fbz'"}) {
        assert(parse(start+"<a:entry><a:title>FB2</a:title><a:link rel='http://opds-spec.org/acquisition' "+
                     attrs+"/></a:entry></a:feed>",base,c));
        assert(c.entries.size()==1 && c.entries.front().ext=="fbz");
    }
    assert(!parse("<html>Sign in</html>",base,c));
    assert(!parse(start+entry,base,c));
    assert(!parse(start+entry+"</feed>",base,c));
    assert(!parse(start+"<a:entry><a:title>News</a:title></a:entry></a:feed>",base,c));
    assert(!parse("<!DOCTYPE feed>"+start+entry+"</a:feed>",base,c));
    assert(filename({"../x:y","","","epub",true})=="_.._x_y.epub");
    auto variant=[](std::string id,std::string file) {
        return "<a:entry><a:id>"+id+"</a:id><a:title>Same title</a:title>"
            "<a:link type='application/epub+zip' length='1024' rel='http://opds-spec.org/acquisition' href='"+
            file+"'/></a:entry>";
    };
    auto plain=variant("urn:gutenberg:1342:2","1342.epub.noimages");
    auto illustrated=variant("urn:gutenberg:1342:3","1342.epub3.images");
    assert(parse(start+plain+illustrated+plain+variant("urn:gutenberg:99:2","99.epub")+"</a:feed>",base,c));
    assert(c.entries.size()==2 && c.entries[0].editions.size()==2);
    assert(c.entries[0].editions[0].images==Images::Without);
    assert(c.entries[0].editions[1].images==Images::With && c.entries[0].editions[1].bytes==1024);
    assert(c.entries[0].editions[1].format=="EPUB3");
    assert(parse(start+variant("a:1","1.epub")+variant("a:2","2.epub")+"</a:feed>",base,c));
    assert(c.entries.size()==2);
    Search search;
    assert(parse_description(R"(<OpenSearchDescription><Url type="text/html" template="/web?q={searchTerms}"/>
        <Url type="application/atom+xml;profile=opds-catalog" template="../books?q={searchTerms}&amp;page={startPage?}"/></OpenSearchDescription>)",base,search));
    assert(search.expand("中 &+А")=="https://books.example/books?q=%E4%B8%AD%20%26%2B%D0%90&page=1");
    assert(!parse_description("<html/>",base,search));
    assert(parse(start+entry+R"(<a:link rel="search" type="application/atom+xml" href="?q={searchTerms}"/>
        <a:link rel="previous" href="?s=0"/><a:link rel="first" href="/root"/>
        <a:link rel="last" href="?s=100"/></a:feed>)",base,c));
    assert(c.first=="https://books.example/root" && !c.prev.empty() && !c.last.empty());
    assert(c.search.expand("a b")=="https://books.example/opds/root?q=a%20b");
    assert(parse(start+entry+"</a:feed>","https://www.gutenberg.org/ebooks/search.opds/",c));
    assert(c.search.expand("Austen")=="https://www.gutenberg.org/ebooks/search.opds/?query=Austen");
    assert(parse(start+entry+"</a:feed>","https://www.gutenberg.org.example/ebooks/search.opds/",c));
    assert(!c.search.available());
    for(int i=1;i<argc;i++) {
        std::ifstream in(argv[i],std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(in)),{});
        if(data.find("<OpenSearchDescription")!=data.npos) {
            Search actual;
            assert(parse_description(data,"https://opds2.ebooksgratuits.org/index.php/feed/search",actual));
            std::cout<<"OpenSearch: "<<actual.expand("Jules Verne")<<std::endl;
            continue;
        }
        bool gutenberg=data.find("gutenberg.org/catalog/osd-books.xml")!=data.npos;
        assert(parse(data,gutenberg?"https://www.gutenberg.org/ebooks/search.opds/":base,c));
        std::cout<<argv[i]<<" entries="<<c.entries.size()<<" next="<<c.next<<std::endl;
        if(gutenberg && data.find("No records found.")!=data.npos) { assert(c.entries.empty()); continue; }
        assert(!c.entries.empty());
        if(c.entries.front().id=="urn:gutenberg:1342") {
            const auto &b=c.entries.front();
            assert(!b.cover.empty() && !b.summary.empty() && !b.author.empty() && b.language=="en" && b.published=="1998-06-01");
            auto &v=b.editions;
            std::cout<<"editions="<<v.size()<<std::endl;
            for(auto &e:v) std::cout<<e.format<<" "<<e.bytes<<" "<<e.url<<std::endl;
        }
    }
    std::cout<<"OPDS tests passed\n";
}
