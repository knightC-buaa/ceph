// -*- mode:C++; tab-width:8; c-basic-offset:2; indent-tabs-mode:nil -*-
// vim: ts=8 sw=2 sts=2 expandtab

#include "BtreeAllocator.h"

#include <bit>
#include <limits>

#include "common/config_proxy.h"
#include "common/debug.h"

#define dout_context cct
#define dout_subsys ceph_subsys_bluestore
#undef  dout_prefix
#define dout_prefix *_dout << "BtreeAllocator "

/*
 * This is a helper function that can be used by the allocator to find
 * a suitable block to allocate. This will search the specified B-tree
 * looking for a block that matches the specified criteria.
 */
uint64_t BtreeAllocator::_pick_block_after(uint64_t *cursor,
					   uint64_t size,
					   uint64_t align)
{
  auto rs_start = range_tree.lower_bound(*cursor);
  for (auto rs = rs_start; rs != range_tree.end(); ++rs) {
    uint64_t offset = rs->first;
    if (offset + size <= rs->second) {
      *cursor = offset + size;
      return offset;
    }
  }
  if (*cursor == 0) {
    // If we already started from beginning, don't bother with searching from beginning
    return -1ULL;
  }
  // If we reached end, start from beginning till cursor.
  for (auto rs = range_tree.begin(); rs != rs_start; ++rs) {
    uint64_t offset = rs->first;
    if (offset + size <= rs->second) {
      *cursor = offset + size;
      return offset;
    }
  }
  return -1ULL;
}

uint64_t BtreeAllocator::_pick_block_fits(uint64_t size,
                                        uint64_t align)
{
  // instead of searching from cursor, just pick the smallest range which fits
  // the needs
  auto rs_start = range_size_tree.lower_bound(range_value_t{0,size});
  for (auto rs = rs_start; rs != range_size_tree.end(); ++rs) {
    uint64_t offset = rs->start;
    if (offset + size <= rs->start + rs->size) {
      return offset;
    }
  }
  return -1ULL;
}

void BtreeAllocator::_add_to_tree(uint64_t start, uint64_t size)
{
  ceph_assert(size != 0);

  uint64_t end = start + size;

  auto rs_after = range_tree.upper_bound(start);

  /* Make sure we don't overlap with either of our neighbors */
  auto rs_before = range_tree.end();
  if (rs_after != range_tree.begin()) {
    rs_before = std::prev(rs_after);
  }

  bool merge_before = (rs_before != range_tree.end() && rs_before->second == start);
  bool merge_after = (rs_after != range_tree.end() && rs_after->first == end);

  if (merge_before && merge_after) {
    // | before   |//////| after |
    // | before >>>>>>>>>>>>>>>  |
    range_seg_t seg_before{rs_before->first, rs_before->second};
    range_seg_t seg_after{rs_after->first, rs_after->second};
    // expand the head seg before rs_{before,after} are invalidated
    rs_before->second = seg_after.end;
    // remove the tail seg from offset tree
    range_tree.erase(rs_after);
    // remove the head and tail seg from size tree
    range_size_tree.erase(seg_before);
    range_size_tree.erase(seg_after);
    // insert the merged seg into size tree
    range_size_tree.emplace(seg_before.start, seg_after.end);
  } else if (merge_before) {
    // | before   |//////|
    // | before >>>>>>>> |
    // remove the head seg from the size tree
    range_seg_t seg_before{rs_before->first, rs_before->second};
    range_size_tree.erase(seg_before);
    // expand the head seg in the offset tree
    rs_before->second = end;
    // insert the merged seg into size tree
    range_size_tree.emplace(seg_before.start, end);
  } else if (merge_after) {
    // |//////| after |
    // | merge after  |
    // remove the tail seg from size tree
    range_seg_t seg_after{rs_after->first, rs_after->second};
    range_size_tree.erase(seg_after);
    // remove the tail seg from offset tree
    range_tree.erase(rs_after);
    // insert the merged seg
    range_tree.emplace(start, seg_after.end);
    range_size_tree.emplace(start, seg_after.end);
  } else {
    // no neighbours
    range_tree.emplace_hint(rs_after, start, end);
    range_size_tree.emplace(start, end);
  }
  num_free += size;
}

// 前置条件（调用方保证）：
//   - rs 指向空闲 run [rs->first, rs->second)，且
//     rs->first <= start < end <= rs->second（区间非空，完整落在该 run 内）。
//     下面的 left_over / right_over 用 != 判断，只有在此前提下才分别
//     等价于 rs->first < start 和 end < rs->second。
//   - 调用方需持有锁。
// 行为：
//   从入参 rs 指向的 run 中摘除 [start, end)：[rs->first, start) 与
//   [end, rs->second) 非空则各保留为独立 run；两棵树同步增删，
//   num_free 减去 end - start。
// 后置条件（rs 是 in/out 参数）：
//   rs 指向地址序上第一个起点 >= end 的 run；不存在则为 end()。
//   这保证 _try_remove_from_tree() 的 do-while 每轮都从下一个待处理 run
//   继续，不会重复处理已摘除的区间。
__attribute__((optimize("O0"))) void BtreeAllocator::_process_range_removal(
    uint64_t start, uint64_t end, BtreeAllocator::range_tree_t::iterator& rs)
{
  ceph_assert(rs != range_tree.end() && rs->first <= start && start < end &&
              end <= rs->second);
  bool left_over = (rs->first != start); // true 即 rs->first < start
  bool right_over = (rs->second != end); // true 即 end < rs->second

  range_seg_t seg_whole{rs->first, rs->second};
  range_size_tree.erase(seg_whole);

  // | left <|////|  right |
  if (left_over && right_over) {
    // shink the left seg in offset tree
    // this should be done before calling any emplace/emplace_hint
    // on range_tree since they invalidate rs iterator.
    rs->second = start;
    // insert the shrinked left seg back into size tree
    range_size_tree.emplace(seg_whole.start, start);

    // add the spin-off right seg
    range_seg_t seg_after{end, seg_whole.end};
    // emplace_hint() may invalidate `rs` (node split/rebalance), so keep the
    // iterator it returns instead of incrementing the stale one.
    rs = range_tree.emplace_hint(rs, seg_after.start, seg_after.end);
    range_size_tree.emplace(seg_after);
  } else if (left_over) {
    // | left <|///////////|
    // shrink the left seg in the offset tree
    rs->second = start;
    // insert the shrinked left seg back into size tree
    range_size_tree.emplace(seg_whole.start, start);
    rs++;
  } else if (right_over) {
    // |//////////| right |
    // remove the whole seg from offset tree
    rs = range_tree.erase(rs);
    // add the spin-off right seg
    range_seg_t seg_after{end, seg_whole.end};
    auto ret = range_tree.emplace(seg_after.start, seg_after.end);
    ceph_assert(ret.second);
    // 让 rs 指向新插入的残余段 [end, seg_after.end)：它的起点就是 end，
    // 且原 run 已擦除，故它是第一个起点 >= end 的 run，满足后置条件。
    rs = ret.first;
    range_size_tree.emplace(seg_after);
  } else {
    rs = range_tree.erase(rs);
  }
  num_free -= (end - start);
}

void BtreeAllocator::_remove_from_tree(uint64_t start, uint64_t size)
{
  uint64_t end = start + size;

  ceph_assert(size != 0);
  ceph_assert(size <= num_free);

  // Make sure we completely overlap with someone
  auto rs = range_tree.lower_bound(start);
  if ((rs == range_tree.end() || rs->first > start) && rs != range_tree.begin()) {
    --rs;
  }
  ceph_assert(rs != range_tree.end());
  ceph_assert(rs->first <= start);
  ceph_assert(rs->second >= end);

  // in this call, rs is guaranteed to contain [start, end)
  _process_range_removal(start, end, rs);
}

/*
 * TEMP: 本地练习用的语义草稿，提交前删除。
 *
 * 尝试从空闲集合中移除 [start, start + size)。
 *
 * 查询区间从左到右被切分成连续的片段，每个片段调用一次
 * cb(offset, length, found)；这些片段恰好完整覆盖查询区间
 * （长度之和等于 size，无空洞、无重叠）。
 *   - found == true ：该片段原本是空闲的，且已从 range_tree /
 *                     range_size_tree 中删除（num_free 相应减少）；
 *   - found == false：该片段不是空闲的；两棵树保持不变。
 * 没有失败模式：无法移除的部分只会上报，而不会被拒绝。
 * 调用方必须持有锁。
 */
__attribute__((optimize("O0"))) void BtreeAllocator::_try_remove_from_tree(
    uint64_t start, uint64_t size,
    std::function<void(uint64_t, uint64_t, bool)> cb)
{
  uint64_t end = start + size;

  ceph_assert(size != 0);

  // 记号：查询区间为 [start, end)，其中 end = start + size（size > 0）；
  // 空闲 run 记作 [F, B)（F/B 取 front/back 首字母，右端开）。
  // 目标：把 rs 定位到地址序上第一个与 [start, end) 相交的 run。

  // lower_bound(start) 返回第一个满足 F >= start 的 run，记作 [F_0, B_0)，
  // 故必有 start <= F_0；不存在则为 end()。
  auto rs = range_tree.lower_bound(start);

  // rs != begin() 时，其前驱 [F_-1, B_-1) 是唯一可能"起点在 start 之前、
  // 又伸进查询区间"的 run：只要 B_-1 > start 就回退一步。
  // 按 start 的位置分四种情形：
  //   case 1  F_-1 < start < B_-1    start 在前驱 run 内部   -> rs = 前驱
  //   case 2  B_-1 <= start <= F_0   start 落在两 run 之间   -> rs 不动（start == F_0 为边界）
  //   case 3  rs == end()            start 在所有 run 之后   -> rs 不动，下面提前return
  //   case 4  rs == begin()          没有前驱, start <= F_0  -> rs 不动（见下方）
  if (rs != range_tree.begin()) {
    auto prev = std::prev(rs);
    if (prev->second > start) {
      rs = prev; // case 1
    }
  }
  // case 4 说明：rs == begin() 时不存在前驱，start 或落在首 run 之前、
  // 或正好压在首 run 起点；空树时 begin() == end()，与 case 3 合并处理。

  // 没有 run 与 [start, end) 相交：整个查询区间作为一段非空闲上报并返回。
  // 覆盖以下情形：
  //   - case 3：rs == end()，start 在所有 run 之后；
  //   - case 2 且 F_0 >= end（记作 case 2.1）：end 没够到下一个 run；
  //   - case 4 且 F_0 >= end：整个查询都在首 run 之前。
  if (rs == range_tree.end() || rs->first >= end) {
    cb(start, size, false);
    return;
  }

  // 能走到这里说明存在交叠，即 case 1、case 2.2（case 2 且 F_0 < end）
  // 或 case 4 且 F_0 < end。
  // 下面按地址向后逐段处理：空闲片段从两棵树中
  // 摘除并回调 found = true，非空闲片段只回调 found = false，直到
  // [start, end) 被完整覆盖。
  do {

    //FIXME: this is apparently wrong since _process_range_removal might
    // invalidate existing iterators.
    // Not a big deal so far since this method is not in use - it's called
    // when making Hybrid allocator from a regular one. Which isn't an option
    // for BtreeAllocator for now.
    // start 可能还在 rs 起点之前：首轮是 case 2.2 / case 4 的缝隙，
    // 之后是相邻两个 run 之间的缝隙。先把 [start, rs->first) 作为非空闲段
    // 上报，再把 start 夹到 rs 起点，从而保证 F <= start（不会左伸出）。
    if (start < rs->first) {
      cb(start, rs->first - start, false);
      start = rs->first;
    }

    // 取 rs->second 与查询终点 end 的较小值，保证 range_end <= B
    // （不会右伸出）；结合上面的夹紧，[F, B) 必然覆盖 [start, range_end)，
    // 这正是 _process_range_removal() 要求的前置条件。
    auto range_end = std::min(rs->second, end);
    _process_range_removal(start, range_end, rs);
    cb(start, range_end - start, true);
    start = range_end;
  } while (rs != range_tree.end() && rs->first < end && start < end);
  if (start < end) {
    cb(start, end - start, false);
  }
}

int64_t BtreeAllocator::_allocate(
  uint64_t want,
  uint64_t unit,
  uint64_t max_alloc_size,
  int64_t  hint,
  PExtentVector* extents)
{
  uint64_t allocated = 0;
  while (allocated < want) {
    uint64_t offset, length;
    int r = _allocate(std::min(max_alloc_size, want - allocated),
                      unit, hint, &offset, &length);
    if (r < 0) {
      // Allocation failed.
      break;
    }
    extents->emplace_back(offset, length);
    allocated += length;
  }
  ceph_assert(range_size_tree.size() == range_tree.size());
  return allocated ? allocated : -ENOSPC;
}

int BtreeAllocator::_allocate(
  uint64_t size,
  uint64_t unit,
  int64_t  hint,
  uint64_t *offset,
  uint64_t *length)
{
  uint64_t max_size = 0;
  if (auto p = range_size_tree.rbegin(); p != range_size_tree.rend()) {
    max_size = p->size;
  }

  bool force_range_size_alloc = false;
  if (max_size < size) {
    if (max_size < unit) {
      return -ENOSPC;
    }
    size = p2align(max_size, unit);
    ceph_assert(size > 0);
    force_range_size_alloc = true;
  }

  const int free_pct = num_free * 100 / device_size;
  uint64_t start = 0;
  /*
   * If we're running low on space switch to using the size
   * sorted B-tree (best-fit).
   */
  if (force_range_size_alloc ||
      max_size < range_size_alloc_threshold ||
      free_pct < range_size_alloc_free_pct) {
    do {
      start = _pick_block_fits(size, unit);
      dout(20) << __func__ << " best fit=" << start << " size=" << size << dendl;
      if (start != uint64_t(-1ULL)) {
        break;
      }
      // try to collect smaller extents as we could fail to retrieve
      // that large block due to misaligned extents
      size = p2align(size >> 1, unit);
    } while (size >= unit);
  } else {
    do {
      /*
       * Find the largest power of 2 block size that evenly divides the
       * requested size. This is used to try to allocate blocks with similar
       * alignment from the same area (i.e. same cursor bucket) but it does
       * not guarantee that other allocations sizes may exist in the same
       * region.
       */
      uint64_t dummy_cursor = (uint64_t)hint;
      uint64_t* cursor = hint == -1 ? &lbas[cbits(size) - 1] : &dummy_cursor;
      start = _pick_block_after(cursor, size, unit);
      dout(20) << __func__ << " first fit=" << start << " size=" << size << dendl;
      if (start != uint64_t(-1ULL)) {
        break;
      }
      // try to collect smaller extents as we could fail to retrieve
      // that large block due to misaligned extents
      size = p2align(size >> 1, unit);
    } while (size >= unit);
  }
  if (start == -1ULL) {
    return -ENOSPC;
  }

  _remove_from_tree(start, size);

  *offset = start;
  *length = size;
  return 0;
}

void BtreeAllocator::_release(const interval_set<uint64_t>& release_set)
{
  for (auto p = release_set.begin(); p != release_set.end(); ++p) {
    const auto offset = p.get_start();
    const auto length = p.get_len();
    ceph_assert(offset + length <= uint64_t(device_size));
    ldout(cct, 10) << __func__ << std::hex
      << " offset 0x" << offset
      << " length 0x" << length
      << std::dec << dendl;
    _add_to_tree(offset, length);
  }
}

void BtreeAllocator::_release(const PExtentVector& release_set) {
  for (auto& e : release_set) {
    ldout(cct, 10) << __func__ << std::hex
      << " offset 0x" << e.offset
      << " length 0x" << e.length
      << std::dec << dendl;
    _add_to_tree(e.offset, e.length);
  }
}

void BtreeAllocator::_shutdown()
{
  range_size_tree.clear();
  range_tree.clear();
}

BtreeAllocator::BtreeAllocator(CephContext* cct,
			       int64_t device_size,
			       int64_t block_size,
			       uint64_t max_mem,
			       std::string_view name) :
  AllocatorBase(name, device_size, block_size),
  AllocatorPerf(cct, name),
  range_size_alloc_threshold(
    cct->_conf.get_val<uint64_t>("bluestore_avl_alloc_bf_threshold")),
  range_size_alloc_free_pct(
    cct->_conf.get_val<uint64_t>("bluestore_avl_alloc_bf_free_pct")),
  range_count_cap(max_mem / sizeof(range_seg_t)),
  cct(cct)
{}

BtreeAllocator::BtreeAllocator(CephContext* cct,
			       int64_t device_size,
			       int64_t block_size,
			       std::string_view name) :
  BtreeAllocator(cct, device_size, block_size, 0 /* max_mem */, name)
{}

BtreeAllocator::~BtreeAllocator()
{
  shutdown();
}

int64_t BtreeAllocator::allocate(
  uint64_t want,
  uint64_t unit,
  uint64_t max_alloc_size,
  int64_t  hint,
  PExtentVector* extents)
{
  ldout(cct, 10) << __func__ << std::hex
                 << " want 0x" << want
                 << " unit 0x" << unit
                 << " max_alloc_size 0x" << max_alloc_size
                 << " hint 0x" << hint
                 << std::dec << dendl;
  ceph_assert(std::has_single_bit(unit));
  ceph_assert(want % unit == 0);

  if (max_alloc_size == 0) {
    max_alloc_size = want;
  }
  if (constexpr auto cap = std::numeric_limits<decltype(bluestore_pextent_t::length)>::max();
      max_alloc_size >= cap) {
    max_alloc_size = p2align(uint64_t(cap), (uint64_t)block_size);
  }
  auto lock_wait_start = mono_clock::now();

  std::lock_guard l(lock);

  auto lock_acquired = mono_clock::now();

  auto ret = _allocate(want, unit, max_alloc_size, hint, extents);

  logger->tinc_with_max(
      l_bluestore_allocator_alloc_process_lat,
      mono_clock::now() - lock_acquired);
  logger->tinc_with_max(
      l_bluestore_allocator_lock_wait_lat,
      lock_acquired - lock_wait_start);

  return ret;
}

void BtreeAllocator::release(const interval_set<uint64_t>& release_set) {
  std::lock_guard l(lock);
  _release(release_set);
}

uint64_t BtreeAllocator::get_free()
{
  std::lock_guard l(lock);
  return num_free;
}

double BtreeAllocator::get_fragmentation()
{
  std::lock_guard l(lock);
  return _get_fragmentation();
}

void BtreeAllocator::dump()
{
  std::lock_guard l(lock);
  _dump();
}

void BtreeAllocator::_dump() const
{
  ldout(cct, 0) << __func__ << " range_tree: " << dendl;
  for (auto& rs : range_tree) {
    ldout(cct, 0) << std::hex
      << "0x" << rs.first << "~" << rs.second
      << std::dec
      << dendl;
  }

  ldout(cct, 0) << __func__ << " range_size_tree: " << dendl;
  for (auto& rs : range_size_tree) {
    ldout(cct, 0) << std::hex
      << "0x" << rs.size << "@" << rs.start
      << std::dec
      << dendl;
  }
}

void BtreeAllocator::foreach(std::function<void(uint64_t offset, uint64_t length)> notify)
{
  std::lock_guard l(lock);
  for (auto& rs : range_tree) {
    notify(rs.first, rs.second - rs.first);
  }
}

uint64_t BtreeAllocator::get_free_extents(
  uint64_t range_begin,
  uint64_t range_end,
  size_t max_count,
  free_extent_vector_t* out)
{
  ceph_assert(range_begin <= range_end);
  if (range_begin == range_end) {
    return range_end;
  }

  std::lock_guard l(lock);
  // lower_bound gives first segment with start >= range_begin.
  // The previous segment may start before range_begin but extend into the range.
  auto it = range_tree.lower_bound(range_begin);
  if (it != range_tree.begin()) {
    auto prev = std::prev(it);
    if (prev->second > range_begin) {
      it = prev;
    }
  }
  size_t n = 0;
  max_count--;  // if 0, wraps to SIZE_MAX so n <= max_count is always true (unbounded)
  while (it != range_tree.end() && it->first < range_end &&
         (n <= max_count)) {
    uint64_t lo = std::max(it->first, range_begin);
    uint64_t hi = std::min(it->second, range_end);
    out->emplace_back(lo, hi - lo);
    ++it;
    ++n;
  }
  if (it == range_tree.end() || it->first >= range_end) {
    return range_end;
  }
  // Stopped on the count cap: resume from the next, not-yet-emitted extent.
  return it->first;
}

void BtreeAllocator::init_add_free(uint64_t offset, uint64_t length)
{
  if (!length)
    return;
  std::lock_guard l(lock);
  ceph_assert(offset + length <= uint64_t(device_size));
  ldout(cct, 10) << __func__ << std::hex
                 << " offset 0x" << offset
                 << " length 0x" << length
                 << std::dec << dendl;
  _add_to_tree(offset, length);
}

void BtreeAllocator::init_rm_free(uint64_t offset, uint64_t length)
{
  if (!length)
    return;
  std::lock_guard l(lock);
  ceph_assert(offset + length <= uint64_t(device_size));
  ldout(cct, 10) << __func__ << std::hex
                 << " offset 0x" << offset
                 << " length 0x" << length
                 << std::dec << dendl;
  _remove_from_tree(offset, length);
}

void BtreeAllocator::shutdown()
{
  std::lock_guard l(lock);
  _shutdown();
}
