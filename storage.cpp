using namespace std;

/*
===============================================================
STORAGE CORE
Classes/components:
- VirtualDisk
- BufferCache
- DiskScheduler
Also includes the shared FileSystem abstract interface.

Dashboard features represented:
- 256-block virtual disk
- block allocation / free space
- buffer-cache telemetry
- FCFS / SSTF / SCAN disk scheduling

Primary professor explanation:
"This member is responsible for the simulated physical storage layer and
the common filesystem interface used by FAT, NTFS and ext4."
===============================================================
This file is a responsibility extract from the original single-file
C++ simulator. It is intended for contribution/presentation tracking.
The complete compilable source is also included in the ZIP as
Original_Full_Project.cpp.
===============================================================
*/

#include <iostream>
#include <vector>
#include <string>
#include <sstream>
#include <memory>
#include <map>
#include <set>
#include <array>
#include <iomanip>
#include <chrono>
#include <ctime>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <cstdint>
#include <fstream>
#include <queue>
#include <list>
#include <random>

constexpr size_t DEFAULT_BLOCK_COUNT = 256;
constexpr size_t BLOCK_SIZE_BYTES = 1024; // 1 KB block
constexpr uint16_t FAT_ENTRY_FREE = 0x0000;
constexpr uint16_t FAT_ENTRY_RESERVED = 0xFFF0;
constexpr uint16_t FAT_ENTRY_BAD = 0xFFF7;
constexpr uint16_t FAT_ENTRY_EOF = 0xFFFF;

enum class FileType {
    REGULAR_FILE,
    DIRECTORY
};

enum class FSType {
    FAT,
    NTFS,
    EXT4
};

struct BlockMetadata {
    int blockNumber{-1};
    bool isAllocated{false};
    string ownerTag{"FREE"};
    string purpose{"Unassigned"};
    uint32_t sequenceIndex{0};
};

struct DiskBlock {
    array<uint8_t, BLOCK_SIZE_BYTES> data{};
    BlockMetadata meta{};

    DiskBlock() {
        data.fill(0);
    }
};

class VirtualDisk {
private:
    size_t totalBlocks;
    size_t blockSize;
    vector<DiskBlock> blocks;
    vector<bool> allocationBitmap;
    size_t readOperationsCount{0};
    size_t writeOperationsCount{0};

public:
    VirtualDisk(size_t blockCount = DEFAULT_BLOCK_COUNT, size_t bSize = BLOCK_SIZE_BYTES)
        : totalBlocks(blockCount), blockSize(bSize), blocks(blockCount), allocationBitmap(blockCount, false) {
        for (size_t i = 0; i < totalBlocks; ++i) {
            blocks[i].meta.blockNumber = static_cast<int>(i);
            blocks[i].meta.isAllocated = false;
            blocks[i].meta.ownerTag = "FREE";
            blocks[i].meta.purpose = "Unassigned";
        }
    }

    bool readBlock(size_t blockNum, vector<uint8_t>& outBuffer) {
        if (blockNum >= totalBlocks) return false;
        outBuffer.resize(blockSize);
        memcpy(outBuffer.data(), blocks[blockNum].data.data(), blockSize);
        readOperationsCount++;
        return true;
    }

    bool writeBlock(size_t blockNum, const vector<uint8_t>& inBuffer, const string& owner = "", const string& purpose = "") {
        if (blockNum >= totalBlocks) return false;
        size_t bytesToCopy = min(inBuffer.size(), blockSize);
        memcpy(blocks[blockNum].data.data(), inBuffer.data(), bytesToCopy);
        if (bytesToCopy < blockSize) {
            memset(blocks[blockNum].data.data() + bytesToCopy, 0, blockSize - bytesToCopy);
        }
        allocationBitmap[blockNum] = true;
        blocks[blockNum].meta.isAllocated = true;
        if (!owner.empty()) blocks[blockNum].meta.ownerTag = owner;
        if (!purpose.empty()) blocks[blockNum].meta.purpose = purpose;
        writeOperationsCount++;
        return true;
    }

    int allocateBlock(const string& owner, const string& purpose) {
        for (size_t i = 0; i < totalBlocks; ++i) {
            if (!allocationBitmap[i]) {
                allocationBitmap[i] = true;
                blocks[i].meta.isAllocated = true;
                blocks[i].meta.ownerTag = owner;
                blocks[i].meta.purpose = purpose;
                blocks[i].data.fill(0);
                return static_cast<int>(i);
            }
        }
        return -1; // Disk Full
    }

    bool allocateSpecificBlock(size_t blockNum, const string& owner, const string& purpose) {
        if (blockNum >= totalBlocks || allocationBitmap[blockNum]) return false;
        allocationBitmap[blockNum] = true;
        blocks[blockNum].meta.isAllocated = true;
        blocks[blockNum].meta.ownerTag = owner;
        blocks[blockNum].meta.purpose = purpose;
        blocks[blockNum].data.fill(0);
        return true;
    }

    bool freeBlock(size_t blockNum) {
        if (blockNum >= totalBlocks) return false;
        allocationBitmap[blockNum] = false;
        blocks[blockNum].meta.isAllocated = false;
        blocks[blockNum].meta.ownerTag = "FREE";
        blocks[blockNum].meta.purpose = "Unassigned";
        blocks[blockNum].data.fill(0);
        return true;
    }

    bool isFree(size_t blockNum) const {
        if (blockNum >= totalBlocks) return false;
        return !allocationBitmap[blockNum];
    }

    const BlockMetadata& getBlockInfo(size_t blockNum) const {
        return blocks.at(blockNum).meta;
    }

    void setBlockInfo(size_t blockNum, const string& owner, const string& purpose, uint32_t seq = 0) {
        if (blockNum < totalBlocks) {
            blocks[blockNum].meta.ownerTag = owner;
            blocks[blockNum].meta.purpose = purpose;
            blocks[blockNum].meta.sequenceIndex = seq;
        }
    }

    size_t getTotalBlocks() const { return totalBlocks; }
    size_t getBlockSize() const { return blockSize; }
    size_t getUsedBlocksCount() const {
        size_t count = 0;
        for (bool bit : allocationBitmap) if (bit) count++;
        return count;
    }
    size_t getFreeBlocksCount() const { return totalBlocks - getUsedBlocksCount(); }
    size_t getReadOps() const { return readOperationsCount; }
    size_t getWriteOps() const { return writeOperationsCount; }

    void formatDisk() {
        for (size_t i = 0; i < totalBlocks; ++i) {
            blocks[i].data.fill(0);
            blocks[i].meta.isAllocated = false;
            blocks[i].meta.ownerTag = "FREE";
            blocks[i].meta.purpose = "Unassigned";
            blocks[i].meta.sequenceIndex = 0;
            allocationBitmap[i] = false;
        }
        readOperationsCount = 0;
        writeOperationsCount = 0;
    }
};

class BufferCache {
private:
    size_t capacity;
    list<size_t> lruList;
    map<size_t, pair<vector<uint8_t>, list<size_t>::iterator>> cacheMap;
    size_t hits{0};
    size_t misses{0};

public:
    BufferCache(size_t cap = 16) : capacity(cap) {}

    bool get(size_t blockNum, vector<uint8_t>& outData) {
        auto it = cacheMap.find(blockNum);
        if (it == cacheMap.end()) {
            misses++;
            return false;
        }
        hits++;
        lruList.erase(it->second.second);
        lruList.push_front(blockNum);
        it->second.second = lruList.begin();
        outData = it->second.first;
        return true;
    }

    void put(size_t blockNum, const vector<uint8_t>& data) {
        auto it = cacheMap.find(blockNum);
        if (it != cacheMap.end()) {
            lruList.erase(it->second.second);
            lruList.push_front(blockNum);
            it->second.second = lruList.begin();
            it->second.first = data;
            return;
        }
        if (cacheMap.size() >= capacity) {
            size_t lruBlock = lruList.back();
            lruList.pop_back();
            cacheMap.erase(lruBlock);
        }
        lruList.push_front(blockNum);
        cacheMap[blockNum] = { data, lruList.begin() };
    }

    void invalidate(size_t blockNum) {
        auto it = cacheMap.find(blockNum);
        if (it != cacheMap.end()) {
            lruList.erase(it->second.second);
            cacheMap.erase(it);
        }
    }

    void clear() {
        cacheMap.clear();
        lruList.clear();
        hits = 0;
        misses = 0;
    }

    size_t getHits() const { return hits; }
    size_t getMisses() const { return misses; }
    double getHitRatio() const {
        size_t total = hits + misses;
        return total == 0 ? 0.0 : (static_cast<double>(hits) / total) * 100.0;
    }
};

struct DiskScheduleResult {
    string algorithm;
    vector<int> seekSequence;
    int totalSeekDistance{0};
    double averageSeekDistance{0.0};
};

class DiskScheduler {
public:
    static DiskScheduleResult scheduleFCFS(int initialHead, const vector<int>& requests) {
        DiskScheduleResult res;
        res.algorithm = "FCFS (First-Come, First-Served)";
        int currentHead = initialHead;
        res.seekSequence.push_back(currentHead);

        for (int req : requests) {
            res.totalSeekDistance += abs(req - currentHead);
            currentHead = req;
            res.seekSequence.push_back(currentHead);
        }
        if (!requests.empty()) {
            res.averageSeekDistance = static_cast<double>(res.totalSeekDistance) / requests.size();
        }
        return res;
    }

    static DiskScheduleResult scheduleSSTF(int initialHead, const vector<int>& requests) {
        DiskScheduleResult res;
        res.algorithm = "SSTF (Shortest Seek Time First)";
        int currentHead = initialHead;
        res.seekSequence.push_back(currentHead);
        vector<int> pending = requests;

        while (!pending.empty()) {
            auto closestIt = min_element(pending.begin(), pending.end(),
                [currentHead](int a, int b) {
                    return abs(a - currentHead) < abs(b - currentHead);
                });
            int nextBlock = *closestIt;
            res.totalSeekDistance += abs(nextBlock - currentHead);
            currentHead = nextBlock;
            res.seekSequence.push_back(currentHead);
            pending.erase(closestIt);
        }
        if (!requests.empty()) {
            res.averageSeekDistance = static_cast<double>(res.totalSeekDistance) / requests.size();
        }
        return res;
    }

    static DiskScheduleResult scheduleSCAN(int initialHead, const vector<int>& requests, int maxTrack = 255, bool directionUp = true) {
        DiskScheduleResult res;
        res.algorithm = "SCAN (Elevator Algorithm)";
        int currentHead = initialHead;
        res.seekSequence.push_back(currentHead);

        vector<int> left, right;
        for (int r : requests) {
            if (r < initialHead) left.push_back(r);
            else right.push_back(r);
        }
        sort(left.begin(), left.end());
        sort(right.begin(), right.end());

        if (directionUp) {
            for (int track : right) {
                res.totalSeekDistance += abs(track - currentHead);
                currentHead = track;
                res.seekSequence.push_back(currentHead);
            }
            if (!left.empty() && currentHead != maxTrack) {
                res.totalSeekDistance += abs(maxTrack - currentHead);
                currentHead = maxTrack;
                res.seekSequence.push_back(currentHead);
            }
            reverse(left.begin(), left.end());
            for (int track : left) {
                res.totalSeekDistance += abs(track - currentHead);
                currentHead = track;
                res.seekSequence.push_back(currentHead);
            }
        } else {
            reverse(left.begin(), left.end());
            for (int track : left) {
                res.totalSeekDistance += abs(track - currentHead);
                currentHead = track;
                res.seekSequence.push_back(currentHead);
            }
            if (!right.empty() && currentHead != 0) {
                res.totalSeekDistance += abs(0 - currentHead);
                currentHead = 0;
                res.seekSequence.push_back(currentHead);
            }
            for (int track : right) {
                res.totalSeekDistance += abs(track - currentHead);
                currentHead = track;
                res.seekSequence.push_back(currentHead);
            }
        }
        if (!requests.empty()) {
            res.averageSeekDistance = static_cast<double>(res.totalSeekDistance) / requests.size();
        }
        return res;
    }
};

struct Extent {
    uint32_t startBlock{0};
    uint32_t blockCount{0};
};

struct FileMetadata {
    string path;
    string name;
    FileType type{FileType::REGULAR_FILE};
    size_t sizeBytes{0};
    size_t allocatedBlocksCount{0};
    vector<int> allocatedBlocks;
    string creationTime;
    string modifiedTime;
    // FAT specific
    uint16_t startingCluster{0};
    vector<uint16_t> fatChain;
    // NTFS specific
    int mftRecordIndex{-1};
    vector<Extent> dataRuns;
    bool isResident{false};
    // ext4 specific
    int inodeNumber{-1};
    vector<Extent> extents;
    int blockGroup{0};
};

struct FSFragmentationReport {
    size_t totalBlocks{0};
    size_t usedBlocks{0};
    size_t freeBlocks{0};
    double utilizationPercent{0.0};
    size_t freeExtentsCount{0};
    size_t largestContiguousFreeBlockCount{0};
    double externalFragmentationPercent{0.0};
    size_t fileFragmentedCount{0};
};

class FileSystem {
protected:
    shared_ptr<VirtualDisk> virtualDisk;
    BufferCache bufferCache;
    vector<string> operationLog;

    string getTimestamp() {
        auto now = chrono::system_clock::now();
        time_t tt = chrono::system_clock::to_time_t(now);
        char buf[64];
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", localtime(&tt));
        return string(buf);
    }

    void log(const string& op) {
        operationLog.push_back("[" + getTimestamp() + "] " + op);
    }

public:
    FileSystem(shared_ptr<VirtualDisk> disk) : virtualDisk(disk), bufferCache(32) {}
    virtual ~FileSystem() = default;

    virtual FSType getFSType() const = 0;
    virtual string getFSName() const = 0;
    virtual bool format() = 0;

    virtual bool createFile(const string& path, size_t sizeBytes, const string& content = "") = 0;
    virtual bool deleteFile(const string& path) = 0;
    virtual bool writeFile(const string& path, size_t offset, const string& data) = 0;
    virtual string readFile(const string& path, size_t offset = 0, size_t count = 0) = 0;
    virtual bool renameFile(const string& oldPath, const string& newPath) = 0;

    virtual bool createDirectory(const string& path) = 0;
    virtual bool deleteDirectory(const string& path) = 0;
    virtual vector<string> listDirectory(const string& path) = 0;

    virtual bool getFileMetadata(const string& path, FileMetadata& outMeta) = 0;
    virtual FSFragmentationReport getFragmentation() = 0;

    virtual void simulateCrash(int stage) = 0;
    virtual vector<string> checkConsistency(bool autoRepair) = 0;

    const vector<string>& getLogs() const { return operationLog; }
    void clearLogs() { operationLog.clear(); }
    BufferCache& getBufferCache() { return bufferCache; }
    shared_ptr<VirtualDisk> getVirtualDisk() { return virtualDisk; }
};

