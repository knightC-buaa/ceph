// -*- mode:C++; tab-width:8; c-basic-offset:2; indent-tabs-mode:nil -*-
// vim: ts=8 sw=2 sts=2 expandtab

/*
 * In memory space allocator test cases.
 * Author: Ramesh Chander, Ramesh.Chander@sandisk.com
 */
#include <iostream>
#include <vector>
#include <boost/random/mersenne_twister.hpp> // for boost::mt11213b
#include <boost/scoped_ptr.hpp>
#include <gtest/gtest.h>

#include "common/Cond.h"
#include "common/errno.h"
#include "include/stringify.h"
#include "include/Context.h"
#include "os/bluestore/Allocator.h"
#include "os/bluestore/AvlAllocator.h"
#include "os/bluestore/BtreeAllocator.h"

using namespace std;

typedef boost::mt11213b gen_type;

class AllocTest : public ::testing::TestWithParam<const char*> {

public:
  boost::scoped_ptr<Allocator> alloc;
  AllocTest(): alloc(0) { }
  void init_alloc(int64_t size, uint64_t min_alloc_size) {
    std::cout << "Creating alloc type " << string(GetParam()) << " \n";
    alloc.reset(Allocator::create(g_ceph_context, GetParam(), size,
				  min_alloc_size));
  }

  void init_close() {
    alloc.reset(0);
  }
  void dump_alloc() {
    alloc->dump();
  }
};

TEST_P(AllocTest, test_alloc_init)
{
  int64_t blocks = 64;
  init_alloc(blocks, 1);
  ASSERT_EQ(0U, alloc->get_free());
  alloc->shutdown(); 
  blocks = 1024 * 2 + 16;
  init_alloc(blocks, 1);
  ASSERT_EQ(0U, alloc->get_free());
  alloc->shutdown(); 
  blocks = 1024 * 2;
  init_alloc(blocks, 1);
  ASSERT_EQ(alloc->get_free(), (uint64_t) 0);
}

TEST_P(AllocTest, test_init_add_free)
{
  int64_t block_size = 1024;
  int64_t capacity = 4 * 1024 * block_size;

  {
    init_alloc(capacity, block_size);

    auto free = alloc->get_free();
    alloc->init_add_free(block_size, 0);
    ASSERT_EQ(free, alloc->get_free());

    alloc->init_rm_free(block_size, 0);
    ASSERT_EQ(free, alloc->get_free());
  }
}

TEST_P(AllocTest, test_alloc_min_alloc)
{
  int64_t block_size = 4096;
  int64_t capacity = 1024 * block_size;

  {
    init_alloc(capacity, block_size);

    alloc->init_add_free(block_size, block_size);
    dump_alloc();
    PExtentVector extents;
    EXPECT_EQ(block_size, alloc->allocate(block_size, block_size,
					  0, (int64_t) -1, &extents));
  }

  /*
   * Allocate extent and make sure all comes in single extent.
   */   
  {
    init_alloc(capacity, block_size);
    alloc->init_add_free(0, block_size * 4);
    PExtentVector extents;
    EXPECT_EQ(4*block_size,
	      alloc->allocate(4 * (uint64_t)block_size, (uint64_t) block_size,
			      0, (int64_t) -1, &extents));
    EXPECT_EQ(1u, extents.size());
    EXPECT_EQ(extents[0].length, 4 * block_size);
  }

  /*
   * Allocate extent and make sure we get two different extents.
   */
  {
    init_alloc(capacity, block_size);
    alloc->init_add_free(0, block_size * 2);
    alloc->init_add_free(3 * block_size, block_size * 2);
    PExtentVector extents;
  
    EXPECT_EQ(4*block_size,
	      alloc->allocate(4 * (uint64_t)block_size, (uint64_t) block_size,
			      0, (int64_t) -1, &extents));
    EXPECT_EQ(2u, extents.size());
    EXPECT_EQ(extents[0].length, 2 * block_size);
    EXPECT_EQ(extents[1].length, 2 * block_size);
  }
  alloc->shutdown();
}

TEST_P(AllocTest, test_alloc_min_max_alloc)
{
  int64_t block_size = 4096;

  int64_t capacity = 1024 * block_size;
  init_alloc(capacity, block_size);

  /*
   * Make sure we get all extents different when
   * min_alloc_size == max_alloc_size
   */
  {
    init_alloc(capacity, block_size);
    alloc->init_add_free(0, block_size * 4);
    PExtentVector extents;
    EXPECT_EQ(4*block_size,
	      alloc->allocate(4 * (uint64_t)block_size, (uint64_t) block_size,
			      block_size, (int64_t) -1, &extents));
    for (auto e : extents) {
      EXPECT_EQ(e.length, block_size);
    }
    EXPECT_EQ(4u, extents.size());
  }


  /*
   * Make sure we get extents of length max_alloc size
   * when max alloc size > min_alloc size
   */
  {
    init_alloc(capacity, block_size);
    alloc->init_add_free(0, block_size * 4);
    PExtentVector extents;
    EXPECT_EQ(4*block_size,
	      alloc->allocate(4 * (uint64_t)block_size, (uint64_t) block_size,
			      2 * block_size, (int64_t) -1, &extents));
    EXPECT_EQ(2u, extents.size());
    for (auto& e : extents) {
      EXPECT_EQ(e.length, block_size * 2);
    }
  }

  /*
   * Make sure allocations are of min_alloc_size when min_alloc_size > block_size.
   */
  {
    init_alloc(capacity, block_size);
    alloc->init_add_free(0, block_size * 1024);
    PExtentVector extents;
    EXPECT_EQ(1024 * block_size,
	      alloc->allocate(1024 * (uint64_t)block_size,
			      (uint64_t) block_size * 4,
			      block_size * 4, (int64_t) -1, &extents));
    for (auto& e : extents) {
      EXPECT_EQ(e.length, block_size * 4);
    }
    EXPECT_EQ(1024u/4, extents.size());
  }

  /*
   * Allocate and free.
   */
  {
    init_alloc(capacity, block_size);
    alloc->init_add_free(0, block_size * 16);
    PExtentVector extents;
    EXPECT_EQ(16 * block_size,
	      alloc->allocate(16 * (uint64_t)block_size, (uint64_t) block_size,
			      2 * block_size, (int64_t) -1, &extents));

    EXPECT_EQ(extents.size(), 8u);
    for (auto& e : extents) {
      EXPECT_EQ(e.length, 2 * block_size);
    }
  }
}

TEST_P(AllocTest, test_alloc_failure)
{
  if (!(GetParam() == string("stupid") ||
    GetParam() == string("avl") ||
    GetParam() == string("bitmap") ||
    GetParam() == string("hybrid"))) {
    // new generation allocator(s) don't care about other-than-4K alignment
    // hence the test case is not applicable
    GTEST_SKIP() << "skipping for 'unaligned' allocators";
  }

  int64_t block_size = 4096;
  int64_t capacity = 1024 * block_size;

  {
    init_alloc(capacity, block_size);
    alloc->init_add_free(0, block_size * 256);
    alloc->init_add_free(block_size * 512, block_size * 256);

    PExtentVector extents;
    EXPECT_EQ(512 * block_size,
	      alloc->allocate(512 * (uint64_t)block_size,
			      (uint64_t) block_size * 256,
			      block_size * 256, (int64_t) -1, &extents));
    alloc->init_add_free(0, block_size * 256);
    alloc->init_add_free(block_size * 512, block_size * 256);
    extents.clear();
    EXPECT_EQ(-ENOSPC,
	      alloc->allocate(512 * (uint64_t)block_size,
			      (uint64_t) block_size * 512,
			      block_size * 512, (int64_t) -1, &extents));
  }
}

TEST_P(AllocTest, test_alloc_big)
{
  int64_t block_size = 4096;
  int64_t blocks = 104857600;
  int64_t mas = 4096;
  init_alloc(blocks*block_size, block_size);
  alloc->init_add_free(2*block_size, (blocks-2)*block_size);
  for (int64_t big = mas; big < 1048576*128; big*=2) {
    cout << big << std::endl;
    PExtentVector extents;
    EXPECT_EQ(big,
	      alloc->allocate(big, mas, -1, &extents));
  }
}

TEST_P(AllocTest, test_alloc_non_aligned_len)
{
  int64_t block_size = 1 << 12;
  int64_t blocks = (1 << 20) * 100;
  int64_t want_size = 1 << 22;
  int64_t alloc_unit = 1 << 20;
  
  init_alloc(blocks*block_size, block_size);
  alloc->init_add_free(0, 2097152);
  alloc->init_add_free(2097152, 1064960);
  alloc->init_add_free(3670016, 2097152);

  PExtentVector extents;
  EXPECT_EQ(want_size, alloc->allocate(want_size, alloc_unit, -1, &extents));
}

TEST_P(AllocTest, test_alloc_39334)
{
  uint64_t block = 0x4000;
  uint64_t size = 0x5d00000000;

  init_alloc(size, block);
  alloc->init_add_free(0x4000, 0x5cffffc000);
  EXPECT_EQ(size - block, alloc->get_free());
}

TEST_P(AllocTest, test_alloc_fragmentation)
{
  uint64_t capacity = 4 * 1024 * 1024;
  uint64_t alloc_unit = 4096;
  uint64_t want_size = alloc_unit;
  PExtentVector allocated, tmp;

  init_alloc(capacity, alloc_unit);
  alloc->init_add_free(0, capacity);
  bool bitmap_alloc = GetParam() == std::string("bitmap");

  EXPECT_EQ(0.0, alloc->get_fragmentation());

  for (size_t i = 0; i < capacity / alloc_unit; ++i)
  {
    tmp.clear();
    EXPECT_EQ(static_cast<int64_t>(want_size),
      alloc->allocate(want_size, alloc_unit, 0, -1, &tmp));
    allocated.insert(allocated.end(), tmp.begin(), tmp.end());

    // bitmap fragmentation calculation doesn't provide such constant
    // estimate
    if (!bitmap_alloc) {
      EXPECT_EQ(0.0, alloc->get_fragmentation());
    }
  }
  tmp.clear();
  EXPECT_EQ(-ENOSPC, alloc->allocate(want_size, alloc_unit, 0, -1, &tmp));

  if (!(GetParam() == string("stupid") || GetParam() == string("bitmap"))) {
    GTEST_SKIP() << "skipping for specific allocators";
  }

  for (size_t i = 0; i < allocated.size(); i += 2)
  {
    interval_set<uint64_t> release_set;
    release_set.insert(allocated[i].offset, allocated[i].length);
    alloc->release(release_set);
  }
  EXPECT_EQ(1.0, alloc->get_fragmentation());

  for (size_t i = 1; i < allocated.size() / 2; i += 2)
  {
    interval_set<uint64_t> release_set;
    release_set.insert(allocated[i].offset, allocated[i].length);
    alloc->release(release_set);
  }
  if (bitmap_alloc) {
    // fragmentation = one l1 slot is free + one l1 slot is partial
    EXPECT_EQ(50U, uint64_t(alloc->get_fragmentation() * 100));
  } else {
    // fragmentation approx = 257 intervals / 768 max intervals
    EXPECT_EQ(33u, uint64_t(alloc->get_fragmentation() * 100));
  }

  for (size_t i = allocated.size() / 2 + 1; i < allocated.size(); i += 2)
  {
    interval_set<uint64_t> release_set;
    release_set.insert(allocated[i].offset, allocated[i].length);
    alloc->release(release_set);
  }
  // doing some rounding trick as stupid allocator doesn't merge all the 
  // extents that causes some minor fragmentation (minor bug or by-design behavior?).
  // Hence leaving just two 
  // digits after decimal point due to this.
  EXPECT_EQ(0u, uint64_t(alloc->get_fragmentation() * 100));
}

TEST_P(AllocTest, test_fragmentation_score_0)
{
  uint64_t capacity = 16LL * 1024 * 1024 * 1024; //16 GB, very small
  uint64_t alloc_unit = 4096;

  init_alloc(capacity, alloc_unit);
  alloc->init_add_free(0, capacity);
  EXPECT_EQ(0, alloc->get_fragmentation_score());

  // alloc every 100M, should get very small score
  for (uint64_t pos = 0; pos < capacity; pos +=  100 * 1024 * 1024) {
    alloc->init_rm_free(pos, alloc_unit);
  }
  EXPECT_LT(alloc->get_fragmentation_score(), 0.0001); // frag < 0.01%
  for (uint64_t pos = 0; pos < capacity; pos +=  100 * 1024 * 1024) {
    // put back
    alloc->init_add_free(pos, alloc_unit);
  }

  // 10% space is trashed, rest is free, small score
  for (uint64_t pos = 0; pos < capacity / 10; pos +=  3 * alloc_unit) {
    alloc->init_rm_free(pos, alloc_unit);
  }
  EXPECT_LT(0.01, alloc->get_fragmentation_score()); // 1% < frag < 10%
  EXPECT_LT(alloc->get_fragmentation_score(), 0.1);
}

TEST_P(AllocTest, test_fragmentation_score_some)
{
  uint64_t capacity = 1024 * 1024 * 1024; //1 GB, very small
  uint64_t alloc_unit = 4096;

  init_alloc(capacity, alloc_unit);
  alloc->init_add_free(0, capacity);
  // half (in 16 chunks) is completely free,
  // other half completely fragmented, expect less than 50% fragmentation score
  for (uint64_t chunk = 0; chunk < capacity; chunk += capacity / 16) {
    for (uint64_t pos = 0; pos < capacity / 32; pos += alloc_unit * 3) {
      alloc->init_rm_free(chunk + pos, alloc_unit);
    }
  }
  EXPECT_LT(alloc->get_fragmentation_score(), 0.5); // f < 50%

  init_alloc(capacity, alloc_unit);
  alloc->init_add_free(0, capacity);
  // half (in 16 chunks) is completely full,
  // other half completely fragmented, expect really high fragmentation score
  for (uint64_t chunk = 0; chunk < capacity; chunk += capacity / 16) {
    alloc->init_rm_free(chunk + capacity / 32, capacity / 32);
    for (uint64_t pos = 0; pos < capacity / 32; pos += alloc_unit * 3) {
      alloc->init_rm_free(chunk + pos, alloc_unit);
    }
  }
  EXPECT_LT(0.9, alloc->get_fragmentation_score()); // 50% < f
}

TEST_P(AllocTest, test_fragmentation_score_1)
{
  uint64_t capacity = 1024 * 1024 * 1024; //1 GB, very small
  uint64_t alloc_unit = 4096;

  init_alloc(capacity, alloc_unit);
  alloc->init_add_free(0, capacity);
  // alloc every second AU, max fragmentation
  for (uint64_t pos = 0; pos < capacity; pos += alloc_unit * 2) {
    alloc->init_rm_free(pos, alloc_unit);
  }
  EXPECT_LT(0.99, alloc->get_fragmentation_score()); // 99% < f

  init_alloc(capacity, alloc_unit);
  alloc->init_add_free(0, capacity);
  // 1 allocated, 4 empty; expect very high score
  for (uint64_t pos = 0; pos < capacity; pos += alloc_unit * 5) {
    alloc->init_rm_free(pos, alloc_unit);
  }
  EXPECT_LT(0.90, alloc->get_fragmentation_score()); // 90% < f
}

TEST_P(AllocTest, test_dump_fragmentation_score)
{
  uint64_t capacity = 1024 * 1024 * 1024;
  uint64_t one_alloc_max = 2 * 1024 * 1024;
  uint64_t alloc_unit = 4096;
  uint64_t want_size = alloc_unit;
  uint64_t rounds = 10;
  uint64_t actions_per_round = 1000;
  PExtentVector allocated, tmp;
  gen_type rng;

  init_alloc(capacity, alloc_unit);
  alloc->init_add_free(0, capacity);

  EXPECT_EQ(0.0, alloc->get_fragmentation());
  EXPECT_EQ(0.0, alloc->get_fragmentation_score());

  uint64_t allocated_cnt = 0;
  for (size_t round = 0; round < rounds ; round++) {
    for (size_t j = 0; j < actions_per_round ; j++) {
      //free or allocate ?
      if ( rng() % capacity >= allocated_cnt ) {
	//allocate
	want_size = ( rng() % one_alloc_max ) / alloc_unit * alloc_unit + alloc_unit;
	tmp.clear();
        int64_t r = alloc->allocate(want_size, alloc_unit, 0, -1, &tmp);
        if (r > 0) {
          for (auto& t: tmp) {
            if (t.length > 0)
              allocated.push_back(t);
          }
          allocated_cnt += r;
        }
      } else {
	//free
	ceph_assert(allocated.size() > 0);
	size_t item = rng() % allocated.size();
	ceph_assert(allocated[item].length > 0);
	allocated_cnt -= allocated[item].length;
	interval_set<uint64_t> release_set;
	release_set.insert(allocated[item].offset, allocated[item].length);
	alloc->release(release_set);
	std::swap(allocated[item], allocated[allocated.size() - 1]);
	allocated.resize(allocated.size() - 1);
      }
    }

    size_t free_sum = 0;
    auto iterated_allocation = [&](size_t off, size_t len) {
      ceph_assert(len > 0);
      free_sum += len;
    };
    alloc->foreach(iterated_allocation);
    EXPECT_GT(1, alloc->get_fragmentation_score());
    EXPECT_EQ(capacity, free_sum + allocated_cnt);
  }

  for (size_t i = 0; i < allocated.size(); i ++)
  {
    interval_set<uint64_t> release_set;
    release_set.insert(allocated[i].offset, allocated[i].length);
    alloc->release(release_set);
  }
}

TEST_P(AllocTest, test_alloc_bug_24598)
{
  if (string(GetParam()) != "bitmap")
    return;
  
  uint64_t capacity = 0x2625a0000ull;
  uint64_t alloc_unit = 0x4000;
  uint64_t want_size = 0x200000;
  PExtentVector allocated, tmp;

  init_alloc(capacity, alloc_unit);

  alloc->init_add_free(0x4800000, 0x100000);
  alloc->init_add_free(0x4a00000, 0x100000);

  alloc->init_rm_free(0x4800000, 0x100000);
  alloc->init_rm_free(0x4a00000, 0x100000);

  alloc->init_add_free(0x3f00000, 0x500000);
  alloc->init_add_free(0x4500000, 0x100000);
  alloc->init_add_free(0x4700000, 0x100000);
  alloc->init_add_free(0x4900000, 0x100000);
  alloc->init_add_free(0x4b00000, 0x200000);

  EXPECT_EQ(static_cast<int64_t>(want_size),
	    alloc->allocate(want_size, 0x100000, 0, -1, &tmp));
  EXPECT_EQ(1u, tmp.size());
  EXPECT_EQ(0x4b00000u, tmp[0].offset);
  EXPECT_EQ(0x200000u, tmp[0].length);
}

//Verifies issue from
//http://tracker.ceph.com/issues/40703
//
TEST_P(AllocTest, test_alloc_big2)
{
  int64_t block_size = 4096;
  int64_t blocks = 1048576 * 2;
  int64_t mas = 1024*1024;
  init_alloc(blocks*block_size, block_size);
  alloc->init_add_free(0, blocks * block_size);

  PExtentVector extents;
  uint64_t need = block_size * blocks / 4; // 2GB
  EXPECT_EQ(need,
      alloc->allocate(need, mas, -1, &extents));
  need = block_size * blocks / 4; // 2GB
  extents.clear();
  EXPECT_EQ(need,
      alloc->allocate(need, mas, -1, &extents));
  EXPECT_TRUE(extents[0].length > 0);
}

//Verifies stuck 4GB chunk allocation
//in StupidAllocator
//
TEST_P(AllocTest, test_alloc_big3)
{
  int64_t block_size = 4096;
  int64_t blocks = 1048576 * 2;
  int64_t mas = 1024*1024;
  init_alloc(blocks*block_size, block_size);
  alloc->init_add_free(0, blocks * block_size);

  PExtentVector extents;
  uint64_t need = block_size * blocks / 2; // 4GB
  EXPECT_EQ(need,
      alloc->allocate(need, mas, -1, &extents));
  EXPECT_TRUE(extents[0].length > 0);
}

TEST_P(AllocTest, test_alloc_contiguous)
{
  int64_t block_size = 0x1000;
  int64_t capacity = block_size * 1024 * 1024;

  {
    init_alloc(capacity, block_size);

    alloc->init_add_free(0, capacity);
    PExtentVector extents;
    uint64_t need = 4 * block_size;
    EXPECT_EQ(need,
      alloc->allocate(need, need,
        0, (int64_t)-1, &extents));
    EXPECT_EQ(1u, extents.size());
    EXPECT_EQ(extents[0].offset, 0);
    EXPECT_EQ(extents[0].length, 4 * block_size);

    extents.clear();
    EXPECT_EQ(need,
      alloc->allocate(need, need,
        0, (int64_t)-1, &extents));
    EXPECT_EQ(1u, extents.size());
    EXPECT_EQ(extents[0].offset, 4 * block_size);
    EXPECT_EQ(extents[0].length, 4 * block_size);
  }

  alloc->shutdown();
}

TEST_P(AllocTest, test_alloc_47883)
{
  if (!(GetParam() == string("stupid") ||
        GetParam() == string("avl") ||
        GetParam() == string("bitmap") ||
        GetParam() == string("hybrid"))) {
    // new generation allocator(s) don't care about other-than-4K alignment
    // hence the test case is not applicable
    GTEST_SKIP() << "skipping for 'unaligned' allocators";
  }
  uint64_t block = 0x1000;
  uint64_t size = 1599858540544ul;

  init_alloc(size, block);

  alloc->init_add_free(0x1b970000, 0x26000);
  alloc->init_add_free(0x1747e9d5000, 0x493000);
  alloc->init_add_free(0x1747ee6a000, 0x196000);

  PExtentVector extents;
  auto need = 0x3f980000;
  auto got = alloc->allocate(need, 0x10000, 0, (int64_t)-1, &extents);
  EXPECT_GE(got, 0x630000);
}

TEST_P(AllocTest, test_alloc_50656_best_fit)
{
  uint64_t block = 0x1000;
  uint64_t size = 0x3b9e400000;

  init_alloc(size, block);

  // too few free extents - causes best fit mode for avls
  for (size_t i = 0; i < 0x10; i++) {
    alloc->init_add_free(i * 2 * 0x100000, 0x100000);
  }

  alloc->init_add_free(0x1e1bd13000, 0x404000);

  PExtentVector extents;
  auto need = 0x400000;
  auto got = alloc->allocate(need, 0x10000, 0, (int64_t)-1, &extents);
  EXPECT_GT(got, 0);
  EXPECT_EQ(got, 0x400000);
}

TEST_P(AllocTest, test_alloc_50656_first_fit)
{
  uint64_t block = 0x1000;
  uint64_t size = 0x3b9e400000;

  init_alloc(size, block);

  for (size_t i = 0; i < 0x10000; i += 2) {
    alloc->init_add_free(i * 0x100000, 0x100000);
  }

  alloc->init_add_free(0x1e1bd13000, 0x404000);

  PExtentVector extents;
  auto need = 0x400000;
  auto got = alloc->allocate(need, 0x10000, 0, (int64_t)-1, &extents);
  EXPECT_GT(got, 0);
  EXPECT_EQ(got, 0x400000);
}

TEST_P(AllocTest, test_init_rm_free_unbound)
{
  int64_t block_size = 1024;
  int64_t capacity = 4 * 1024 * block_size;

  {
    init_alloc(capacity, block_size);

    alloc->init_add_free(0, block_size * 2);
    alloc->init_add_free(block_size * 3, block_size * 3);
    alloc->init_add_free(block_size * 7, block_size * 2);

    alloc->init_rm_free(block_size * 4, block_size);
    ASSERT_EQ(alloc->get_free(), block_size * 6);

    auto cb = [&](size_t off, size_t len) {
      cout << std::hex << "0x" << off << "~" << len << std::dec << std::endl;
    };
    alloc->foreach(cb);
  }
}

TEST_P(AllocTest, test_alloc_spatial_locality)
{
  if (GetParam() == string("hybrid_btree2")) {
    // new generation allocator doesn't support legacy
    // spatial locality approach. Which is being able to start searching
    // free extent from the previous lookup success (or externally hinted)
    // position.
    // This looks generally useless on a fragmented volume, it might cause
    // excessive fragmentation and misguide PTL level on SSD drives.
    // Hence the test case is not applicable.
    GTEST_SKIP() << "skipping for hybrid_btree2 allocator";
  }

  int64_t block_size = 0x1000;
  int64_t capacity = 128 * (1ull << 30); // 128GB

  // do allocations with no hint provided hence enabling internal spatial locality
  {
    init_alloc(capacity, block_size);

    alloc->init_add_free(0, capacity);

    PExtentVector extents1;
    PExtentVector extents2;
    PExtentVector extents3;

    uint64_t need = 0x1000;
    EXPECT_EQ(need,
      alloc->allocate(need, need,
        0, (int64_t)-1, &extents1));
    EXPECT_EQ(1u, extents1.size());
    EXPECT_EQ(extents1[0].offset, 0);
    EXPECT_EQ(extents1[0].length, need);

    // mark a large extent allocated
    // to work around bitmap cursor tracking which uses
    // l2 granularity (equal to 32GB for 4K unit).
    uint64_t skip;
    if (GetParam() == string("bitmap")) {
      skip = 32 * (1ull << 30) - need;
      alloc->init_rm_free(need, skip);
    } else {
      skip = 0;
    }

    EXPECT_EQ(need,
      alloc->allocate(need, need,
        0, (int64_t)-1, &extents2));
    EXPECT_EQ(1u, extents2.size());
    EXPECT_EQ(extents2[0].offset, need + skip);
    EXPECT_EQ(extents2[0].length, need);

    {
      // now release the very first 4K extent
      interval_set<uint64_t> release_set;
      release_set.insert(extents1[0].offset, block_size);
      alloc->release(release_set);
    }
    // and now allocate once again, this will get the following LBA,
    // not zero one
    EXPECT_EQ(need,
      alloc->allocate(need, need,
        0, (int64_t)-1, &extents3));
    EXPECT_EQ(1u, extents3.size());
    EXPECT_EQ(extents3[0].offset, need + need + skip);
    EXPECT_EQ(extents3[0].length, need);
    alloc->shutdown();
  }

  // do allocations with zero hint provided hence disabling internal spatial locality
  {
    init_alloc(capacity, block_size);

    alloc->init_add_free(0, capacity);

    PExtentVector extents1;
    PExtentVector extents2;
    PExtentVector extents3;

    uint64_t need = 0x1000;
    EXPECT_EQ(need,
      alloc->allocate(need, need,
        0, (int64_t)0, &extents1));
    EXPECT_EQ(1u, extents1.size());
    EXPECT_EQ(extents1[0].offset, 0);
    EXPECT_EQ(extents1[0].length, need);

    // mark a large extent allocated
    // to work around bitmap cursor tracking which uses
    // l2 granularity (equal to 32GB for 4K unit).
    uint64_t skip;
    if (GetParam() == string("bitmap")) {
      skip = 32 * (1ull << 30) - need;
      alloc->init_rm_free(need, skip);
    } else {
      skip = 0;
    }

    EXPECT_EQ(need,
      alloc->allocate(need, need,
        0, (int64_t)0, &extents2));
    EXPECT_EQ(1u, extents2.size());
    EXPECT_EQ(extents2[0].offset, need + skip);
    EXPECT_EQ(extents2[0].length, need);

    {
      // now release the very first 4K extent
      interval_set<uint64_t> release_set;
      release_set.insert(extents1[0].offset, block_size);
      alloc->release(release_set);
    }
    // and allocate once again, this will get the extent at LBA = 0
    // which just has been released
    EXPECT_EQ(need,
      alloc->allocate(need, need,
        0, (int64_t)0, &extents3));
    EXPECT_EQ(1u, extents3.size());
    EXPECT_EQ(extents3[0].offset, 0);
    EXPECT_EQ(extents3[0].length, need);
    alloc->shutdown();
  }
}


// ====================================================================
// get_free_extents tests
// ====================================================================

TEST_P(AllocTest, test_get_free_extents_empty)
{
  int64_t block_size = 4096;
  int64_t capacity = 16 * block_size;
  init_alloc(capacity, block_size);

  free_extent_vector_t out;
  uint64_t cursor = alloc->get_free_extents(0, capacity, 0, &out);
  EXPECT_GE(cursor, (uint64_t)capacity);
  EXPECT_TRUE(out.empty());
  alloc->shutdown();
}

TEST_P(AllocTest, test_get_free_extents_fully_free)
{
  int64_t block_size = 4096;
  int64_t capacity = 16 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0, capacity);

  free_extent_vector_t out;
  uint64_t cursor = alloc->get_free_extents(0, capacity, 0, &out);
  EXPECT_GE(cursor, (uint64_t)capacity);
  uint64_t total = 0;
  for (auto& e : out) {
    total += e.length;
  }
  EXPECT_EQ((uint64_t)capacity, total);
  alloc->shutdown();
}

// A free extent straddling range_end must be clipped to the range boundary.
TEST_P(AllocTest, test_get_free_extents_clipping_range_end)
{
  int64_t block_size = 4096;
  int64_t capacity = 8 * block_size;
  init_alloc(capacity, block_size);
  // free [4*block, 6*block), query only [0, 5*block)
  alloc->init_add_free(4 * block_size, 2 * block_size);

  uint64_t range_end = 5 * block_size;
  free_extent_vector_t out;
  uint64_t cursor = alloc->get_free_extents(0, range_end, 0, &out);
  EXPECT_GE(cursor, range_end);
  for (auto& e : out) {
    EXPECT_LE(e.offset + e.length, range_end);
  }
  uint64_t total = 0;
  for (auto& e : out) total += e.length;
  EXPECT_EQ((uint64_t)block_size, total);
  alloc->shutdown();
}

// A free extent entirely outside the query range must not be returned.
TEST_P(AllocTest, test_get_free_extents_outside_range)
{
  int64_t block_size = 4096;
  int64_t capacity = 8 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(6 * block_size, block_size);

  uint64_t range_end = 4 * block_size;
  free_extent_vector_t out;
  uint64_t cursor = alloc->get_free_extents(0, range_end, 0, &out);
  EXPECT_GE(cursor, range_end);
  EXPECT_TRUE(out.empty());
  alloc->shutdown();
}

// range_begin == range_end must return immediately with no extents emitted.
TEST_P(AllocTest, test_get_free_extents_empty_range)
{
  int64_t block_size = 4096;
  int64_t capacity = 8 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0, capacity);

  free_extent_vector_t out;
  uint64_t point = 4 * block_size;
  uint64_t cursor = alloc->get_free_extents(point, point, 0, &out);
  EXPECT_EQ(point, cursor);
  EXPECT_TRUE(out.empty());
  alloc->shutdown();
}

// get_free_extents must append to out, not clear it — a pre-existing sentinel
// must survive at index 0.
TEST_P(AllocTest, test_get_free_extents_appends_to_out)
{
  int64_t block_size = 4096;
  int64_t capacity = 8 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0, block_size);

  free_extent_vector_t out;
  out.emplace_back(999u, 1u); // sentinel
  alloc->get_free_extents(0, capacity, 0, &out);
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(999u, out[0].offset);
  EXPECT_EQ(1u, out[0].length);
  EXPECT_EQ(0u, out[1].offset);
  EXPECT_EQ(4096u, out[1].length);
  alloc->shutdown();
}

// Returned extents must be in strictly ascending offset order.
TEST_P(AllocTest, test_get_free_extents_ascending_order)
{
  int64_t block_size = 4096;
  int64_t capacity = 16 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0 * block_size, block_size);
  alloc->init_add_free(4 * block_size, block_size);
  alloc->init_add_free(8 * block_size, block_size);
  alloc->init_add_free(12 * block_size, block_size);

  free_extent_vector_t out;
  alloc->get_free_extents(0, capacity, 0, &out);
  ASSERT_EQ(out.size(), 4u);
  for (size_t i = 1; i < out.size(); ++i) {
    EXPECT_LT(out[i-1].offset, out[i].offset);
  }
  alloc->shutdown();
}

// max_count limits extents per call; the returned cursor is a valid resume
// point so driving it in a loop with max_count=2 covers all 4 extents.
TEST_P(AllocTest, test_get_free_extents_max_count_batching)
{
  int64_t block_size = 4096;
  int64_t capacity = 8 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0 * block_size, block_size);
  alloc->init_add_free(2 * block_size, block_size);
  alloc->init_add_free(4 * block_size, block_size);
  alloc->init_add_free(6 * block_size, block_size);

  free_extent_vector_t out;

  // First batch must respect max_count and must not exhaust all extents.
  uint64_t cursor = alloc->get_free_extents(0, capacity, 2, &out);
  EXPECT_EQ(2u, out.size());
  EXPECT_LT(cursor, (uint64_t)capacity);

  // Resume from cursor until done; each batch must respect max_count.
  int calls = 0;
  while (cursor < (uint64_t)capacity) {
    size_t before = out.size();
    cursor = alloc->get_free_extents(cursor, capacity, 2, &out);
    EXPECT_LE(out.size(), before + 2);
    if (out.size() == before) break;  // no new extents: enumeration complete
    ASSERT_LE(++calls, 10) << "cursor walk did not terminate";
  }
  EXPECT_EQ(4u, out.size());

  // All four offsets must be distinct (no duplicates across batches).
  for (size_t i = 1; i < out.size(); ++i) {
    EXPECT_NE(out[i-1].offset, out[i].offset);
  }
  alloc->shutdown();
}

// Driving get_free_extents in a cursor loop must cover every free byte exactly
// once.
TEST_P(AllocTest, test_get_free_extents_cursor_walk)
{
  int64_t block_size = 4096;
  int64_t capacity = 200 * block_size;
  init_alloc(capacity, block_size);
  for (int i = 0; i < 100; ++i) {
    alloc->init_add_free(2 * i * block_size, block_size);
  }
  uint64_t expected_free = alloc->get_free();

  free_extent_vector_t out;
  uint64_t cursor = 0;
  while (cursor < (uint64_t)capacity) {
    cursor = alloc->get_free_extents(cursor, capacity, 32, &out);
  }
  uint64_t total = 0;
  for (auto& e : out) total += e.length;
  EXPECT_EQ(expected_free, total);
  alloc->shutdown();
}

// max_count=1 walks one extent per call; the walk terminates and yields all
// extents with no skips.
TEST_P(AllocTest, test_get_free_extents_max_count_one)
{
  int64_t block_size = 4096;
  int64_t capacity = 8 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0 * block_size, block_size);
  alloc->init_add_free(2 * block_size, block_size);
  alloc->init_add_free(4 * block_size, block_size);
  alloc->init_add_free(6 * block_size, block_size);

  free_extent_vector_t out;
  uint64_t cursor = 0;
  int iterations = 0;
  while (cursor < (uint64_t)capacity) {
    size_t prev = out.size();
    cursor = alloc->get_free_extents(cursor, capacity, 1, &out);
    EXPECT_LE(out.size(), prev + 1);
    ASSERT_LE(++iterations, 1000) << "cursor walk did not terminate";
  }
  EXPECT_EQ(4u, out.size());
  alloc->shutdown();
}

// ====================================================================
// foreach_interruptible tests
// ====================================================================

TEST_P(AllocTest, test_foreach_interruptible_empty)
{
  int64_t block_size = 4096;
  int64_t capacity = 16 * block_size;
  init_alloc(capacity, block_size);

  int calls = 0;
  alloc->foreach_interruptible([&](uint64_t, uint64_t) { ++calls; });
  EXPECT_EQ(0, calls);
  alloc->shutdown();
}

TEST_P(AllocTest, test_foreach_interruptible_fully_free)
{
  int64_t block_size = 4096;
  int64_t capacity = 16 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0, capacity);

  uint64_t total = 0;
  alloc->foreach_interruptible([&](uint64_t, uint64_t len) { total += len; });
  EXPECT_EQ(alloc->get_free(), total);
  alloc->shutdown();
}

// 50 disjoint free extents: foreach_interruptible must report the correct total.
TEST_P(AllocTest, test_foreach_interruptible_disjoint_extents)
{
  int64_t block_size = 4096;
  int64_t capacity = 100 * block_size;
  init_alloc(capacity, block_size);
  for (int i = 0; i < 50; ++i) {
    alloc->init_add_free(2 * i * block_size, block_size);
  }
  uint64_t expected_free = alloc->get_free();

  uint64_t total = 0;
  alloc->foreach_interruptible([&](uint64_t, uint64_t len) { total += len; });
  EXPECT_EQ(expected_free, total);
  alloc->shutdown();
}

// With no concurrent mutation, foreach_interruptible and foreach must visit the
// exact same (offset, length) pairs in the same order.
TEST_P(AllocTest, test_foreach_interruptible_matches_foreach)
{
  int64_t block_size = 4096;
  int64_t capacity = 100 * block_size;
  init_alloc(capacity, block_size);
  for (int i = 0; i < 50; ++i) {
    alloc->init_add_free(2 * i * block_size, block_size);
  }

  std::vector<std::pair<uint64_t, uint64_t>> fe_extents, fi_extents;
  alloc->foreach([&](uint64_t off, uint64_t len) {
    fe_extents.emplace_back(off, len);
  });
  alloc->foreach_interruptible([&](uint64_t off, uint64_t len) {
    fi_extents.emplace_back(off, len);
  });
  EXPECT_EQ(fe_extents, fi_extents);
  alloc->shutdown();
}

// 1500 disjoint free extents forces foreach_interruptible to issue multiple
// get_free_extents batches (internal batch_size is 1024).
TEST_P(AllocTest, test_foreach_interruptible_many_extents)
{
  int64_t block_size = 4096;
  int64_t capacity = 3000 * block_size;
  init_alloc(capacity, block_size);
  for (int i = 0; i < 1500; ++i) {
    alloc->init_add_free(2 * i * block_size, block_size);
  }
  uint64_t expected_free = alloc->get_free();

  uint64_t total = 0;
  int calls = 0;
  alloc->foreach_interruptible([&](uint64_t, uint64_t len) {
    total += len;
    ++calls;
  });
  EXPECT_EQ(expected_free, total);
  EXPECT_EQ(1500, calls);
  alloc->shutdown();
}

// foreach_interruptible must correctly visit a single free block located at the
// start, middle, and end of the device.
TEST_P(AllocTest, test_foreach_interruptible_single_block_positions)
{
  int64_t block_size = 4096;
  int64_t capacity = 16 * block_size;

  auto run = [&](uint64_t free_offset) {
    init_alloc(capacity, block_size);
    alloc->init_add_free(free_offset, block_size);

    struct Seen { uint64_t offset; uint64_t length; };
    std::vector<Seen> seen;
    alloc->foreach_interruptible([&](uint64_t off, uint64_t len) {
      seen.push_back({off, len});
    });
    ASSERT_EQ(1u, seen.size());
    EXPECT_EQ(free_offset, seen[0].offset);
    EXPECT_EQ((uint64_t)block_size, seen[0].length);
    alloc->shutdown();
  };

  run(0);                    // start of device
  run(8 * block_size);       // middle of device
  run(15 * block_size);      // last block
}

// ====================================================================
// get_free_extents / foreach_interruptible × allocate() / release()
// ====================================================================

// After allocating space from a full device, get_free_extents must report
// exactly the remaining free bytes and must not include any allocated region.
TEST_P(AllocTest, test_get_free_extents_after_allocate)
{
  int64_t block_size = 4096;
  int64_t capacity = 32 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0, capacity);

  PExtentVector allocated;
  ASSERT_GT(alloc->allocate(8 * block_size, block_size, 0, (int64_t)-1, &allocated), 0);

  interval_set<uint64_t> alloc_set;
  for (auto& e : allocated) {
    alloc_set.insert(e.offset, e.length);
  }

  free_extent_vector_t out;
  alloc->get_free_extents(0, capacity, 0, &out);

  uint64_t total = 0;
  for (auto& e : out) {
    total += e.length;
    EXPECT_FALSE(alloc_set.intersects(e.offset, e.length))
      << "free extent [" << e.offset << ", +" << e.length
      << ") overlaps an allocated region";
  }
  EXPECT_EQ(alloc->get_free(), total);
  alloc->shutdown();
}

// After releasing previously allocated extents, get_free_extents must see
// the released space and return the full device capacity as free.
TEST_P(AllocTest, test_get_free_extents_after_release)
{
  int64_t block_size = 4096;
  int64_t capacity = 32 * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0, capacity);

  PExtentVector allocated;
  ASSERT_GT(alloc->allocate(8 * block_size, block_size, 0, (int64_t)-1, &allocated), 0);

  interval_set<uint64_t> release_set;
  for (auto& e : allocated) {
    release_set.insert(e.offset, e.length);
  }
  alloc->release(release_set);
  ASSERT_EQ((uint64_t)capacity, alloc->get_free());

  free_extent_vector_t out;
  alloc->get_free_extents(0, capacity, 0, &out);

  uint64_t total = 0;
  for (auto& e : out) total += e.length;
  EXPECT_EQ((uint64_t)capacity, total);

  // every released byte must be covered by some returned free extent
  interval_set<uint64_t> free_set;
  for (auto& e : out) free_set.insert(e.offset, e.length);
  for (auto [start, len] : release_set) {
    EXPECT_TRUE(free_set.contains(start, len))
      << "released region [" << start << ", +" << len
      << ") not found in free extents";
  }
  alloc->shutdown();
}

// Allocate all blocks one at a time, release every other allocation.
// get_free_extents must account for exactly the released bytes and each
// returned extent must lie entirely within the released set.
TEST_P(AllocTest, test_get_free_extents_fragmented_after_alloc_release)
{
  int64_t block_size = 4096;
  int n_blocks = 32;
  int64_t capacity = n_blocks * block_size;
  init_alloc(capacity, block_size);
  alloc->init_add_free(0, capacity);

  std::vector<PExtentVector> per_block(n_blocks);
  for (int i = 0; i < n_blocks; ++i) {
    int64_t got = alloc->allocate(block_size, block_size, 0, (int64_t)-1, &per_block[i]);
    ASSERT_EQ(block_size, got) << "failed to allocate block " << i;
  }
  ASSERT_EQ(0u, alloc->get_free());

  interval_set<uint64_t> released;
  for (int i = 0; i < n_blocks; i += 2) {
    interval_set<uint64_t> rs;
    for (auto& e : per_block[i]) {
      rs.insert(e.offset, e.length);
      released.insert(e.offset, e.length);
    }
    alloc->release(rs);
  }
  uint64_t expected_free = (uint64_t)(n_blocks / 2) * block_size;
  ASSERT_EQ(expected_free, alloc->get_free());

  free_extent_vector_t out;
  alloc->get_free_extents(0, capacity, 0, &out);

  uint64_t total = 0;
  for (auto& e : out) {
    total += e.length;
    EXPECT_TRUE(released.contains(e.offset, e.length))
      << "free extent [" << e.offset << ", +" << e.length
      << ") is not fully within the released set";
  }
  EXPECT_EQ(expected_free, total);
  alloc->shutdown();
}

// ====================================================================
// Nasty / adversarial cases
// ====================================================================

// A free extent that starts BEFORE range_begin must be clipped on its left
// edge so the returned extent begins at range_begin, not at the extent's
// actual start.  This is the symmetric counterpart of clipping_range_end.
TEST_P(AllocTest, test_get_free_extents_clipping_range_begin)
{
  int64_t block_size = 4096;
  int64_t capacity = 8 * block_size;
  init_alloc(capacity, block_size);
  // free [0, 6*block), query only [4*block, capacity)
  alloc->init_add_free(0, 6 * block_size);

  uint64_t range_begin = 4 * block_size;
  free_extent_vector_t out;
  uint64_t cursor = alloc->get_free_extents(range_begin, capacity, 0, &out);
  EXPECT_GE(cursor, (uint64_t)capacity);
  ASSERT_EQ(1u, out.size());
  EXPECT_EQ((uint64_t)range_begin, out[0].offset);
  EXPECT_EQ((uint64_t)(2 * block_size), out[0].length);
  alloc->shutdown();
}

// 5000 alternating free/allocated single blocks — maximum fragmentation at
// scale.  Stresses cursor arithmetic, tree-walk depth, and termination.
TEST_P(AllocTest, test_get_free_extents_massive_fragmentation)
{
  int64_t block_size = 4096;
  const int n_extents = 5000;
  int64_t capacity = 2 * n_extents * block_size;
  init_alloc(capacity, block_size);
  for (int i = 0; i < n_extents; ++i) {
    alloc->init_add_free(2 * i * block_size, block_size);
  }
  uint64_t expected_free = alloc->get_free();

  free_extent_vector_t out;
  uint64_t cursor = 0;
  int batches = 0;
  while (cursor < (uint64_t)capacity) {
    cursor = alloc->get_free_extents(cursor, capacity, 256, &out);
    ASSERT_LE(++batches, n_extents) << "cursor walk did not terminate";
  }

  ASSERT_EQ((size_t)n_extents, out.size());
  uint64_t total = 0;
  for (size_t i = 0; i < out.size(); ++i) {
    total += out[i].length;
    if (i > 0) {
      EXPECT_LT(out[i-1].offset, out[i].offset)
        << "offsets not strictly ascending at index " << i;
    }
  }
  EXPECT_EQ(expected_free, total);
  alloc->shutdown();
}

// Almost-full device: free space exists only at the very last block.  The
// cursor must skip the entire allocated region to find it.
TEST_P(AllocTest, test_get_free_extents_needle_at_end)
{
  int64_t block_size = 4096;
  int64_t capacity = 10000 * block_size;
  init_alloc(capacity, block_size);
  uint64_t free_offset = (uint64_t)(capacity - block_size);
  alloc->init_add_free(free_offset, block_size);

  free_extent_vector_t out;
  uint64_t cursor = alloc->get_free_extents(0, capacity, 0, &out);
  EXPECT_GE(cursor, (uint64_t)capacity);
  ASSERT_EQ(1u, out.size());
  EXPECT_EQ(free_offset, out[0].offset);
  EXPECT_EQ((uint64_t)block_size, out[0].length);
  alloc->shutdown();
}

INSTANTIATE_TEST_SUITE_P(
  Allocator,
  AllocTest,
  ::testing::Values("stupid", "bitmap", "avl", "hybrid", "btree", "hybrid_btree2"));

/*
 * Regression tests for _try_remove_from_tree() in the AVL / Btree / Btree2
 * allocators.  See https://tracker.ceph.com/issues/80417.
 */

namespace {

constexpr uint64_t _64k = 64 * 1024;   // per-run granularity used below
constexpr uint64_t block_size = 0x1000; // 4 KiB
constexpr uint64_t device_size = 1ull << 30; // 1 GiB

// Print [offset, offset + length) in _64k units, e.g. "[5,10)", to match the
// comments in the tests.  Falls back to hex if not aligned to _64k.
void print_range(std::ostream& os, uint64_t offset, uint64_t length) {
  const uint64_t end = offset + length;
  if (offset % _64k == 0 && end % _64k == 0) {
    os << "[" << offset / _64k << "," << end / _64k << ")";
  } else {
    os << "[0x" << std::hex << offset << ",0x" << end << std::dec << ")";
  }
}

struct cb_rec_t {
  uint64_t offset;
  uint64_t length;
  bool found;
  bool operator==(const cb_rec_t&) const = default;
};

std::ostream& operator<<(std::ostream& os, const cb_rec_t& r) {
  os << "{";
  print_range(os, r.offset, r.length);
  return os << (r.found ? " found" : " missing") << "}";
}

struct extent_t {
  uint64_t offset;
  uint64_t length;
  bool operator==(const extent_t&) const = default;
};

std::ostream& operator<<(std::ostream& os, const extent_t& e) {
  print_range(os, e.offset, e.length);
  return os;
}

// AvlAllocator::_try_remove_from_tree is protected - re-expose it.
class TestAvlAllocator : public AvlAllocator {
public:
  using AvlAllocator::AvlAllocator;
  using AvlAllocator::_try_remove_from_tree;
};

// BtreeAllocator::_try_remove_from_tree is protected - re-expose it.
class TestBtreeAllocator : public BtreeAllocator {
public:
  using BtreeAllocator::BtreeAllocator;
  using BtreeAllocator::_try_remove_from_tree;
};

template <class Alloc>
std::vector<cb_rec_t> collect(Alloc& a, uint64_t start, uint64_t size)
{
  std::vector<cb_rec_t> recs;
  auto cb = [&](uint64_t o, uint64_t l, bool found) {
    recs.push_back({o, l, found});
  };
  a._try_remove_from_tree(start, size, cb);

  // The callback records must be ordered, non-empty and tile the query
  // [start, start + size) exactly, with no gap and no overlap.
  uint64_t next = start;
  for (const auto& r : recs) {
    EXPECT_EQ(next, r.offset) << "records must be contiguous and ordered";
    EXPECT_GT(r.length, 0u) << "zero-length callback record";
    next += r.length;
  }
  EXPECT_EQ(start + size, next) << "records must cover the whole query";
  return recs;
}

template <class Alloc>
std::vector<extent_t> extents(Alloc& a)
{
  std::vector<extent_t> out;
  a.foreach([&](uint64_t o, uint64_t l) { out.push_back({o, l}); });
  return out;
}

// Runs [100,200) and [300,350) in 64 KiB units: the common fixture for the
// single-leaf cases below.
void init_two_runs(TestBtreeAllocator& a)
{
  a.init_add_free(100 * _64k, 100 * _64k);
  a.init_add_free(300 * _64k, 50 * _64k);
}

// Lay down `n` disjoint 64 KiB free runs separated by 64 KiB busy gaps:
// run i occupies [2*i*_64k, (2*i+1)*_64k).  A btree_map<uint64_t, uint64_t>
// holds 15 values per node (TargetNodeSize is 256 bytes), so 16 runs already
// split the root into two leaves, ~40 runs give several leaves, and ~250
// runs need a three-level tree (two levels hold at most 16*15 = 240 values).
void init_alternating_runs(TestBtreeAllocator& a, int n)
{
  for (int i = 0; i < n; ++i) {
    a.init_add_free(2ull * i * _64k, _64k);
  }
}

// Free extents left after removing whole runs [lo, hi] from the layout built
// by init_alternating_runs().
std::vector<extent_t> runs_except(int n, int lo, int hi)
{
  std::vector<extent_t> out;
  for (int i = 0; i < n; ++i) {
    if (i < lo || i > hi) {
      out.push_back({2ull * i * _64k, _64k});
    }
  }
  return out;
}

} // namespace

/*
 * AVL: range_tree uses an overlap comparator, so every free run overlapping
 * the query compares equal to it.  Check that a query spanning several
 * disjoint free runs still starts from the leftmost one and visits all of
 * them in address order: find() is lower_bound() plus an equality check, so
 * it returns the leftmost overlapping run rather than whichever one a tree
 * traversal happens to reach first.
 *
 * Runs are inserted right-to-left so the run that begins first is not the
 * root of the tree.
 */
TEST(AvlAllocator, try_remove_spanning_disjoint_runs)
{
  TestAvlAllocator a(g_ceph_context, device_size, block_size, "avl");
  a.init_add_free(40 * _64k, 10 * _64k);   // C = [40, 50)
  a.init_add_free(20 * _64k, 10 * _64k);   // B = [20, 30)
  a.init_add_free(0 * _64k, 10 * _64k);    // A = [0, 10)

  const uint64_t start = 5 * _64k;
  const uint64_t size = 40 * _64k;      // query [5, 45): trims A and C, eats B
  const uint64_t before = a.get_free();

  auto recs = collect(a, start, size);
  const uint64_t freed = before - a.get_free();

  EXPECT_EQ((std::vector<cb_rec_t>{
    {5 * _64k, 5 * _64k, true},     // A tail [5, 10)
    {10 * _64k, 10 * _64k, false},  // gap [10, 20)
    {20 * _64k, 10 * _64k, true},   // B [20, 30)
    {30 * _64k, 10 * _64k, false},  // gap [30, 40)
    {40 * _64k, 5 * _64k, true},    // C head [40, 45)
  }), recs);
  EXPECT_EQ(20u * _64k, freed);
  EXPECT_EQ((std::vector<extent_t>{
    {0, 5 * _64k}, {45 * _64k, 5 * _64k},
  }), extents(a));
}

// A query fully inside a single run must trim it on both sides and touch
// nothing else.
TEST(AvlAllocator, try_remove_inside_single_run)
{
  TestAvlAllocator a(g_ceph_context, device_size, block_size, "avl");
  a.init_add_free(0, 10 * _64k);
  a.init_add_free(20 * _64k, 10 * _64k);

  auto recs = collect(a, 2 * _64k, 5 * _64k);   // [2, 7) inside [0, 10)
  EXPECT_EQ((std::vector<cb_rec_t>{{2 * _64k, 5 * _64k, true}}), recs);
  EXPECT_EQ((std::vector<extent_t>{
    {0, 2 * _64k}, {7 * _64k, 3 * _64k}, {20 * _64k, 10 * _64k},
  }), extents(a));
}

/*
 * Btree (btree_map): _try_remove_from_tree() used range_tree.find(start), an
 * exact-key lookup that returns end() unless a run begins exactly at 'start'.
 * A run beginning before 'start' and reaching into the query was missed
 * entirely and the whole query reported as not-free.
 *
 * Runs [100,200) and [300,350); query [150,180) sits wholly inside the first.
 */
TEST(BtreeAllocator, try_remove_run_starting_before_query)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  a.init_add_free(100 * _64k, 100 * _64k);
  a.init_add_free(300 * _64k, 50 * _64k);

  const uint64_t start = 150 * _64k;
  const uint64_t size = 30 * _64k;          // [150, 180)
  const uint64_t before = a.get_free();

  auto recs = collect(a, start, size);
  const uint64_t freed = before - a.get_free();

  EXPECT_EQ((std::vector<cb_rec_t>{{150 * _64k, 30 * _64k, true}}), recs);
  EXPECT_EQ(30u * _64k, freed);
  EXPECT_EQ((std::vector<extent_t>{
    {100 * _64k, 50 * _64k}, {180 * _64k, 20 * _64k}, {300 * _64k, 50 * _64k},
  }), extents(a));
}

/*
 * Btree: the successor iterator was cached before _process_range_removal(),
 * which can erase from / emplace into range_tree and invalidate it.  The fix
 * re-acquires the iterator with range_tree.lower_bound(end) after
 * _process_range_removal() is done with its mutations.
 *
 * Runs [0,10),[20,30),[40,50); query [0,45).  The query starts exactly at the
 * first run, so the lookup is not involved.  [0,10) is erased whole, which
 * shifts the remaining slots of the btree leaf down by one: a cached
 * successor iterator would then land on [40,50) and skip [20,30), reporting
 * it as not free.
 */
TEST(BtreeAllocator, try_remove_iterator_stays_valid_across_removal)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  a.init_add_free(0, 10 * _64k);
  a.init_add_free(20 * _64k, 10 * _64k);
  a.init_add_free(40 * _64k, 10 * _64k);

  const uint64_t start = 0;
  const uint64_t size = 45 * _64k;          // [0, 45)
  const uint64_t before = a.get_free();

  auto recs = collect(a, start, size);
  const uint64_t freed = before - a.get_free();

  EXPECT_EQ((std::vector<cb_rec_t>{
    {0, 10 * _64k, true},           // [0, 10)
    {10 * _64k, 10 * _64k, false},  // gap [10, 20)
    {20 * _64k, 10 * _64k, true},   // [20, 30)
    {30 * _64k, 10 * _64k, false},  // gap [30, 40)
    {40 * _64k, 5 * _64k, true},    // [40, 45)
  }), recs);
  EXPECT_EQ(25u * _64k, freed);
  EXPECT_EQ((std::vector<extent_t>{
    {45 * _64k, 5 * _64k},
  }), extents(a));
}

// Query starting past every free run: single not-found record, tree untouched.
TEST(BtreeAllocator, try_remove_entirely_past_free_runs)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  a.init_add_free(0, 10 * _64k);
  a.init_add_free(20 * _64k, 10 * _64k);

  auto recs = collect(a, 30 * _64k, 10 * _64k);   // [30, 40): nothing free
  EXPECT_EQ((std::vector<cb_rec_t>{{30 * _64k, 10 * _64k, false}}), recs);
  EXPECT_EQ((std::vector<extent_t>{
    {0, 10 * _64k}, {20 * _64k, 10 * _64k},
  }), extents(a));
}

// ====================================================================
// _try_remove_from_tree: single-leaf coverage.
// Fixture for the tests below: runs [100,200) and [300,350) in 64 KiB units.
// ====================================================================

// Query starts before the run and ends inside it: the leading part is not
// free, and the run is trimmed on its right edge.
TEST(BtreeAllocator, try_remove_query_starting_before_run)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 50 * _64k, 100 * _64k); // [50, 150)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {50 * _64k, 50 * _64k, false}, // [50, 100)
                {100 * _64k, 50 * _64k, true}, // [100, 150)
            }),
            recs);
  EXPECT_EQ(50u * _64k, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {150 * _64k, 50 * _64k},
                {300 * _64k, 50 * _64k},
            }),
            extents(a));
}

// Query starts in the gap before the first run, covers that run completely
// and ends in the gap before the second run: leading gap, whole-run erase
// and trailing gap in a single call.
TEST(BtreeAllocator, try_remove_whole_run_with_gaps_on_both_sides)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 80 * _64k, 130 * _64k); // [80, 210)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {80 * _64k, 20 * _64k, false}, // [80, 100)
                {100 * _64k, 100 * _64k, true}, // [100, 200)
                {200 * _64k, 10 * _64k, false}, // [200, 210)
            }),
            recs);
  EXPECT_EQ(100u * _64k, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {300 * _64k, 50 * _64k},
            }),
            extents(a));
}

// Query lives entirely in the gap between the two runs.  lower_bound() does
// return a run (not end()), but it starts past the query end: the early
// "nothing intersects" return must still fire and the tree must be untouched.
TEST(BtreeAllocator, try_remove_query_inside_gap)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 210 * _64k, 10 * _64k); // [210, 220)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {210 * _64k, 10 * _64k, false},
            }),
            recs);
  EXPECT_EQ(0u, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {100 * _64k, 100 * _64k},
                {300 * _64k, 50 * _64k},
            }),
            extents(a));
}

// Query ends exactly where the gap after the first run starts: the run's
// end is exclusive, so nothing is free in [200, 300).
TEST(BtreeAllocator, try_remove_query_touching_run_end)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 200 * _64k, 100 * _64k); // [200, 300)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {200 * _64k, 100 * _64k, false},
            }),
            recs);
  EXPECT_EQ(0u, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {100 * _64k, 100 * _64k},
                {300 * _64k, 50 * _64k},
            }),
            extents(a));
}

// Query ends exactly where the first run starts: again no overlap because
// the query end is exclusive.
TEST(BtreeAllocator, try_remove_query_touching_run_start)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 50 * _64k, 50 * _64k); // [50, 100)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {50 * _64k, 50 * _64k, false},
            }),
            recs);
  EXPECT_EQ(0u, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {100 * _64k, 100 * _64k},
                {300 * _64k, 50 * _64k},
            }),
            extents(a));
}

// Query matches a run exactly, and that run is not the first one: the
// lookup must land on the run's own key.
TEST(BtreeAllocator, try_remove_exact_run)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 300 * _64k, 50 * _64k); // [300, 350)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {300 * _64k, 50 * _64k, true},
            }),
            recs);
  EXPECT_EQ(50u * _64k, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {100 * _64k, 100 * _64k},
            }),
            extents(a));
}

// Query starts in the gap before the run and ends exactly at the run's end.
TEST(BtreeAllocator, try_remove_query_ending_at_run_end)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 50 * _64k, 150 * _64k); // [50, 200)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {50 * _64k, 50 * _64k, false}, // [50, 100)
                {100 * _64k, 100 * _64k, true}, // [100, 200)
            }),
            recs);
  EXPECT_EQ(100u * _64k, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {300 * _64k, 50 * _64k},
            }),
            extents(a));
}

// Query sits inside the *last* run: lower_bound() returns end() and only the
// predecessor step can find the overlapping run.
TEST(BtreeAllocator, try_remove_inside_last_run)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 320 * _64k, 10 * _64k); // [320, 330)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {320 * _64k, 10 * _64k, true},
            }),
            recs);
  EXPECT_EQ(10u * _64k, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {100 * _64k, 100 * _64k},
                {300 * _64k, 20 * _64k},
                {330 * _64k, 20 * _64k},
            }),
            extents(a));
}

// One call spanning both runs: found runs separated by not-found gaps, with
// a leading and a trailing not-found segment.
TEST(BtreeAllocator, try_remove_query_spanning_both_runs)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 50 * _64k, 350 * _64k); // [50, 400)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {50 * _64k, 50 * _64k, false}, // [50, 100)
                {100 * _64k, 100 * _64k, true}, // [100, 200)
                {200 * _64k, 100 * _64k, false}, // gap [200, 300)
                {300 * _64k, 50 * _64k, true}, // [300, 350)
                {350 * _64k, 50 * _64k, false}, // [350, 400)
            }),
            recs);
  EXPECT_EQ(150u * _64k, before - a.get_free());
  EXPECT_TRUE(extents(a).empty());
}

// An empty tree has nothing to intersect: one not-found record, no mutation.
TEST(BtreeAllocator, try_remove_on_empty_tree)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");

  auto recs = collect(a, 0, 10 * _64k);
  EXPECT_EQ((std::vector<cb_rec_t>{{0, 10 * _64k, false}}), recs);
  EXPECT_TRUE(extents(a).empty());
  EXPECT_EQ(0u, a.get_free());
}

// Query covers every free run: the tree empties and the allocator must stay
// usable afterwards.
TEST(BtreeAllocator, try_remove_all_free_space)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  auto recs = collect(a, 0, 400 * _64k); // [0, 400)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {0, 100 * _64k, false},
                {100 * _64k, 100 * _64k, true},
                {200 * _64k, 100 * _64k, false},
                {300 * _64k, 50 * _64k, true},
                {350 * _64k, 50 * _64k, false},
            }),
            recs);
  EXPECT_EQ(0u, a.get_free());
  EXPECT_TRUE(extents(a).empty());

  a.init_add_free(0, 10 * _64k);
  EXPECT_EQ(10u * _64k, a.get_free());
  EXPECT_EQ((std::vector<extent_t>{{0, 10 * _64k}}), extents(a));
}

// ====================================================================
// _try_remove_from_tree: multi-node (internal node) coverage.
// Four sizes, each small enough to reason about by hand:
//   16  runs: root leaf splits once (height 2, two leaves)
//   40  runs: several leaves, query spans a leaf boundary
//   40  runs: remove more than a node's worth of runs (underflow / merge)
//   250 runs: three-level tree (a node holds 15 values, 16 children)
// ====================================================================

// 16 runs fill the root leaf (15 values) and the 16th insert splits it:
// the tree is one internal root with two leaf children.  Removing runs
// 4..11 straddles both leaves; the 8 remaining runs force the root to
// collapse back into a single leaf.
TEST(BtreeAllocator, try_remove_across_root_split)
{
  const int n_runs = 16;

  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_alternating_runs(a, n_runs);

  const uint64_t start = 4 * 2 * _64k; // start of run 4
  const uint64_t end = 11 * 2 * _64k + _64k; // end of run 11
  const uint64_t before = a.get_free();

  auto recs = collect(a, start, end - start);
  const uint64_t freed = before - a.get_free();

  // 8 found runs interleaved with 7 gaps.
  ASSERT_EQ(15u, recs.size());
  for (size_t i = 0; i < recs.size(); ++i) {
    EXPECT_EQ(i % 2 == 0, recs[i].found) << "record " << i;
  }
  EXPECT_EQ(start, recs.front().offset);
  EXPECT_EQ(_64k, recs.front().length);
  EXPECT_EQ(end - _64k, recs.back().offset);
  EXPECT_EQ(_64k, recs.back().length);
  EXPECT_EQ(8u * _64k, freed);
  EXPECT_EQ(runs_except(n_runs, 4, 11), extents(a));
}

// 40 runs give several leaves.  Removing runs 10..19 spans a leaf boundary,
// so the erase walk has to hop between nodes.
TEST(BtreeAllocator, try_remove_spanning_leaves)
{
  const int n_runs = 40;

  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_alternating_runs(a, n_runs);

  const uint64_t start = 10 * 2 * _64k; // start of run 10
  const uint64_t end = 19 * 2 * _64k + _64k; // end of run 19
  const uint64_t before = a.get_free();

  auto recs = collect(a, start, end - start);
  const uint64_t freed = before - a.get_free();

  // 10 found runs interleaved with 9 gaps.
  ASSERT_EQ(19u, recs.size());
  for (size_t i = 0; i < recs.size(); ++i) {
    EXPECT_EQ(i % 2 == 0, recs[i].found) << "record " << i;
  }
  EXPECT_EQ(start, recs.front().offset);
  EXPECT_EQ(_64k, recs.front().length);
  EXPECT_EQ(end - _64k, recs.back().offset);
  EXPECT_EQ(_64k, recs.back().length);
  EXPECT_EQ(10u * _64k, freed);
  EXPECT_EQ(runs_except(n_runs, 10, 19), extents(a));
}

// Removing 16 contiguous runs (more than one node can hold) guarantees that
// at least one leaf is emptied completely, driving node underflow and a
// merge with its siblings.
TEST(BtreeAllocator, try_remove_emptying_a_leaf)
{
  const int n_runs = 40;

  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_alternating_runs(a, n_runs);

  const uint64_t start = 12 * 2 * _64k; // start of run 12
  const uint64_t end = 27 * 2 * _64k + _64k; // end of run 27
  const uint64_t before = a.get_free();

  auto recs = collect(a, start, end - start);
  const uint64_t freed = before - a.get_free();

  // 16 found runs interleaved with 15 gaps.
  ASSERT_EQ(31u, recs.size());
  for (size_t i = 0; i < recs.size(); ++i) {
    EXPECT_EQ(i % 2 == 0, recs[i].found) << "record " << i;
  }
  EXPECT_EQ(start, recs.front().offset);
  EXPECT_EQ(_64k, recs.front().length);
  EXPECT_EQ(end - _64k, recs.back().offset);
  EXPECT_EQ(_64k, recs.back().length);
  EXPECT_EQ(16u * _64k, freed);
  EXPECT_EQ(runs_except(n_runs, 12, 27), extents(a));
}

// 250 runs need a three-level tree (two levels hold at most 16*15 = 240
// values).  Removing runs 50..199 crosses many leaves and at least one
// internal node, and drops the remaining 100 runs back to height 2.
TEST(BtreeAllocator, try_remove_across_three_levels)
{
  const int n_runs = 250;

  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_alternating_runs(a, n_runs);

  const uint64_t start = 50 * 2 * _64k; // start of run 50
  const uint64_t end = 199 * 2 * _64k + _64k; // end of run 199
  const uint64_t before = a.get_free();

  auto recs = collect(a, start, end - start);
  const uint64_t freed = before - a.get_free();

  // 150 found runs interleaved with 149 gaps.
  ASSERT_EQ(299u, recs.size());
  for (size_t i = 0; i < recs.size(); ++i) {
    EXPECT_EQ(i % 2 == 0, recs[i].found) << "record " << i;
  }
  EXPECT_EQ(start, recs.front().offset);
  EXPECT_EQ(_64k, recs.front().length);
  EXPECT_EQ(end - _64k, recs.back().offset);
  EXPECT_EQ(_64k, recs.back().length);
  EXPECT_EQ(150u * _64k, freed);
  EXPECT_EQ(runs_except(n_runs, 50, 199), extents(a));

  // range_size_tree must still describe the same free set as range_tree:
  // a 64 KiB allocation must succeed (this also hits _allocate's assert).
  PExtentVector out;
  EXPECT_EQ((int64_t)_64k,
            a.allocate(_64k, block_size, _64k, (int64_t)-1, &out));
}

// Query lies entirely inside one free run (D branch: both edges trimmed) and
// that run is the last entry of a *full* leaf.  Inserting the split-off right
// segment therefore splits the leaf and promotes that last entry to the
// parent.  A cached `rs` iterator is invalidated by the split, so
// `emplace_hint(...); rs++;` reads a stale iterator (one past the node's value
// array): this is the case the 2.4.13 analysis called out, and it must keep
// using the iterator returned by emplace_hint().  A normal build may still pass
// because the stale value is only read by the loop condition after
// `start == end`; run under valgrind/ASan to make the invalid read visible.
//
// 15 runs exactly fill the root leaf (15 values); removing inside run 14
// inserts the 16th value, which splits the root and promotes run 14.
TEST(BtreeAllocator, try_remove_inside_run_forcing_leaf_split)
{
  const int n_runs = 15;         // fills the root leaf exactly
  const int target = n_runs - 1; // last run = last entry of the full leaf
  const uint64_t run_start = 2ull * target * _64k;
  const uint64_t start = run_start + _64k / 4;
  const uint64_t size = _64k / 2; // strictly inside the run

  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_alternating_runs(a, n_runs);

  const uint64_t before = a.get_free();
  auto recs = collect(a, start, size);

  // D branch: the whole query is free, so exactly one found record.
  EXPECT_EQ((std::vector<cb_rec_t>{{start, size, true}}), recs);
  EXPECT_EQ(size, before - a.get_free());

  // The target run becomes [run_start, start) and [start+size, run_start+_64k).
  auto ex = extents(a);
  ASSERT_EQ((size_t)n_runs + 1, ex.size());
  EXPECT_EQ((extent_t{run_start, _64k / 4}), ex[target]);
  EXPECT_EQ((extent_t{start + size, _64k / 4}), ex[target + 1]);
  EXPECT_EQ((extent_t{0, _64k}), ex.front());
  EXPECT_EQ((extent_t{start + size, _64k / 4}), ex.back());

  // range_size_tree must still describe the same free set as range_tree.
  PExtentVector out;
  EXPECT_EQ((int64_t)_64k,
            a.allocate(_64k, block_size, _64k, (int64_t)-1, &out));
}

// ====================================================================
// Known-failing regression cases.
// Both currently expose the unfixed iterator-invalidation bug in
// _try_remove_from_tree(): the walk must re-acquire the iterator after
// _process_range_removal(), instead of reusing `rs` or a cached successor.
// Until the fix lands these two tests hang (there is no assertion failure).
// ====================================================================

// Query starts inside the first run and ends in the gap past its end.  The
// run is shrunk on its left edge and the walk must advance to the next run
// (the gap), then stop at the query end.
TEST(BtreeAllocator, try_remove_query_extending_past_run)
{
  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_two_runs(a);

  const uint64_t before = a.get_free();
  auto recs = collect(a, 150 * _64k, 100 * _64k); // [150, 250)

  EXPECT_EQ((std::vector<cb_rec_t>{
                {150 * _64k, 50 * _64k, true}, // [150, 200)
                {200 * _64k, 50 * _64k, false}, // gap [200, 250)
            }),
            recs);
  EXPECT_EQ(50u * _64k, before - a.get_free());
  EXPECT_EQ((std::vector<extent_t>{
                {100 * _64k, 50 * _64k},
                {300 * _64k, 50 * _64k},
            }),
            extents(a));
}

// Long query that starts inside one run and ends inside another, crossing
// ~1000 runs: exercises prev() across leaves, erase-return across leaves,
// the left-edge trim of the first run followed by a continuation, and the
// right-edge trim of the last run.
TEST(BtreeAllocator, try_remove_query_spanning_many_nodes)
{
  const int n_runs = 2000;

  TestBtreeAllocator a(g_ceph_context, device_size, block_size, "btree");
  init_alternating_runs(a, n_runs);

  const uint64_t start = 500 * 2 * _64k + _64k / 2; // inside run 500
  const uint64_t end = 1500 * 2 * _64k + _64k / 2; // inside run 1500
  const uint64_t before = a.get_free();

  auto recs = collect(a, start, end - start);
  const uint64_t freed = before - a.get_free();

  // 1001 found segments (999 whole runs + two half runs) and 1000 gaps.
  ASSERT_EQ(2001u, recs.size());
  for (size_t i = 0; i < recs.size(); ++i) {
    EXPECT_EQ(i % 2 == 0, recs[i].found) << "record " << i;
  }
  EXPECT_EQ(start, recs.front().offset);
  EXPECT_EQ(_64k / 2, recs.front().length);
  EXPECT_EQ(end - _64k / 2, recs.back().offset);
  EXPECT_EQ(_64k / 2, recs.back().length);
  EXPECT_EQ(1000u * _64k, freed);

  auto ex = extents(a);
  ASSERT_EQ(1001u, ex.size());
  EXPECT_EQ((extent_t{0, _64k}), ex.front());
  EXPECT_EQ((extent_t{500 * 2 * _64k, _64k / 2}), ex[500]);
  EXPECT_EQ((extent_t{end, _64k / 2}), ex[501]);
  EXPECT_EQ((extent_t{1999 * 2 * _64k, _64k}), ex.back());

  // range_size_tree must still describe the same free set as range_tree:
  // a 64 KiB allocation must succeed (this also hits _allocate's assert).
  PExtentVector out;
  EXPECT_EQ((int64_t)_64k,
            a.allocate(_64k, block_size, _64k, (int64_t)-1, &out));
}
