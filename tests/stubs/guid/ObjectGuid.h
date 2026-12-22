// Selftest stand-in for the core's ObjectGuid (PersonInvites holds one in its Note; the tests never read it)
#ifndef PLAYERBOTS_TEST_STUB_OBJECTGUID_H
#define PLAYERBOTS_TEST_STUB_OBJECTGUID_H

#include <cstdint>

class ObjectGuid
{
public:
    ObjectGuid() = default;
    explicit ObjectGuid(uint64_t counter) : _counter(counter) {}
    uint64_t GetCounter() const { return _counter; }

private:
    uint64_t _counter = 0;
};

#endif
