#include "../main/boards/MyPaperS31/cellular/SmsSync.h"
#include <cassert>
#include <cstdio>

using namespace nt26::sms_sync;
struct Message { int index, sort_key; };

int main() {
    Indications batch;
    assert(batch.parse("\r\nOK\r\n+CMTI: \"SM\",24\r\n+CMTI:\"ME\",0\r\n") == 2);
    assert(batch.me.test(0) && batch.sm.test(24) && !batch.unknown);
    assert(batch.parse("+CMTI: \"SM\",24\r\n") == 0);
    assert(batch.parse("+CMTI: \"SM\" , 25 \n+CMTI:\"SM\",256") == 2);
    Indications remaining;
    remaining.merge(batch);
    assert(remaining.sm.count() == 3 && remaining.me.count() == 1);
    assert(batch.parse("OK\r\n") == 0);
    for (auto line : {"+CMTI: \"SM\",257", "+CMTI: \"SM\",-1", "+CMTI:\"MT\",5",
                      "+CMTI: \"ME\",123x", "+CMTI:", "+CMTI:\"SM\","}) {
        Indications bad;
        assert(bad.parse(line) == 1 && bad.unknown && bad.me.none() && bad.sm.none());
    }
    assert(!scope("", Store::ME) && !scope("123", Store::Other));
    assert(scope("123", Store::ME) != scope("123", Store::SM));
    assert(scope("123", Store::SM) != scope("124", Store::SM));
    Message data[3] = {{1,10},{3,30}};
    size_t count = 2;
    auto missing = gaps(data, count, 2, 3, 50);
    assert(missing.test(2) && missing.test(0) && !missing.test(1) && !missing.test(3));
    assert(gaps(data, count, 4, 5, 50).none());
    assert(gaps(data, count, 2, 2, 50).none());
    assert(gaps(data, count, 2, 3, 257).none());
    assert(upsert(data, count, 3, Message{2,20}) && count == 3);
    assert(!upsert(data, count, 3, Message{2,21}) && data[2].sort_key == 21);
    assert(upsert(data, count, 3, Message{4,40}) && data[0].index == 4);
    assert(upsert(data, count, 3, Message{5,1}) && data[0].index == 4 && count == 3);
    puts("SMS sync: indication parsing, coalescing, card/store isolation, gaps and merge OK");
}
