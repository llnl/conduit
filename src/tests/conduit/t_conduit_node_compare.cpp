// Copyright (c) Lawrence Livermore National Security, LLC and other Conduit
// Project developers. See top-level LICENSE AND COPYRIGHT files for dates and
// other details. No copyright assignment is required to contribute to Conduit.

//-----------------------------------------------------------------------------
///
/// file: t_conduit_node_compare.cpp
///
//-----------------------------------------------------------------------------

#include "conduit.hpp"
#include "conduit_utils.hpp"

#include <algorithm>
#include <iostream>
#include <vector>
#include <string>
#include <string.h>
#include "gtest/gtest.h"

using namespace conduit;

// TODO(JRC): Update these tests to more extensively test the 'Node:diff_compatible'
// function and its behavior to only compare against its own contents.

/// Helper Functions ///

std::string to_string(index_t index)
{
    std::ostringstream oss;
    oss << index;
    return oss.str();
}

/// Wrapper Functions ///

bool diff_nodes(const Node &lnode, const Node &rnode, Node &info)
{
    return lnode.diff(rnode, info, 0.0);
}

bool compatible_diff_nodes(const Node &lnode, const Node &rnode, Node &info)
{
    return lnode.diff_compatible(rnode, info, 0.0);
}

typedef bool (*NodeDiffFun)(const Node&, const Node&, Node&);

const NodeDiffFun NODE_DIFF_FUNS[2] = {diff_nodes, compatible_diff_nodes};

/// Testing Functions ///

//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_basic)
{
    for(index_t fi = 0; fi < 2; fi++)
    {
        NodeDiffFun diff_nodes = NODE_DIFF_FUNS[fi];

        { // Self-Similarity Test //
            Node n, info;
            n.set("");
            EXPECT_FALSE(diff_nodes(n, n, info));
        }

        { // Basic Difference Test //
            Node n, o, info;
            n.set(1); o.set(2);
            EXPECT_TRUE(diff_nodes(n, o, info));
        }

        { // Complex Difference Test //
            Node n, o, info;

            int data[3] = {1, 2, 3};
            n.set(data, 2);
            o.set(data, 3);

            if(diff_nodes == compatible_diff_nodes)
            {
                EXPECT_FALSE(diff_nodes(n, o, info));
                EXPECT_TRUE(diff_nodes(o, n, info));
            }
            else
            {
                EXPECT_TRUE(diff_nodes(n, o, info));
            }
        }
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_leaf_numeric)
{
    const DataType::TypeID leaf_tids[10] = { DataType::INT8_ID,
                                             DataType::INT16_ID,
                                             DataType::INT32_ID,
                                             DataType::INT64_ID,
                                             DataType::UINT8_ID,
                                             DataType::UINT16_ID,
                                             DataType::UINT32_ID,
                                             DataType::UINT64_ID,
                                             DataType::FLOAT32_ID,
                                             DataType::FLOAT64_ID};

    // test both diff and diff compat
    for(index_t fi = 0; fi < 2; fi++)
    {
        NodeDiffFun diff_nodes = NODE_DIFF_FUNS[fi];

        // test all types
        for(index_t ti = 0; ti < 10; ti++)
        {
            const DataType::TypeID leaf_tid = leaf_tids[ti];
            DataType leaf_type(leaf_tid,
                               5,
                               5 * DataType::default_bytes(leaf_tid),
                               DataType::default_bytes(leaf_tid),
                               DataType::default_bytes(leaf_tid),
                               Endianness::DEFAULT_ID);

            const index_t type_bytes = leaf_type.stride();
            const index_t leaf_bytes = leaf_type.spanned_bytes();

            int8* n_data = new int8[(size_t)leaf_bytes];
            memset(n_data, 0, (size_t)leaf_bytes);
            Node n(leaf_type, (void*)n_data, true);

            int8* o_data = new int8[(size_t)leaf_bytes];
            memcpy(o_data, n_data, (size_t)leaf_bytes);
            Node o(leaf_type, (void*)o_data, true);

            { // Leaf Similarity Test //
                Node info;
                EXPECT_FALSE(diff_nodes(n, o, info));
            }

            { // Leaf Difference Test //
                Node info;
                memset(o.element_ptr(0), 1, o.dtype().element_bytes());
                memset(o.element_ptr(4), 1, o.dtype().element_bytes());
                bool diff_res =diff_nodes(n, o, info);
                EXPECT_TRUE(diff_res);
                if(!diff_res)
                {
                  n.print();
                  o.print();
                  info.print();
                }

                Node &info_diff = info["value"];
                EXPECT_EQ(info_diff.dtype().id(), leaf_tid);
                EXPECT_EQ(info_diff.dtype().number_of_elements(), 5);
                for(index_t vi = 0; vi < 5; vi++)
                {
                    bool should_uneq = vi == 0 || vi == 4;
                    bool are_uneq = (0 != memcmp(n.element_ptr(vi),
                                                 o.element_ptr(vi),
                                                 (size_t)type_bytes));
                    EXPECT_EQ(are_uneq, should_uneq);
                    if(!diff_res)
                    {
                      unsigned char *n_ele_ptr = (unsigned char *)(n.element_ptr(vi));
                      unsigned char *o_ele_ptr = (unsigned char *)(o.element_ptr(vi));
                      for(int ibytes = 0; ibytes <  o.dtype().element_bytes(); ibytes++)
                      {

                        std::cout << conduit::utils::to_hex_string( int(n_ele_ptr[ibytes])) << " ";
                      }
                      std::cout << " vs ";
                      for(int ibytes = 0; ibytes <  o.dtype().element_bytes(); ibytes++)
                      {
                        std::cout << conduit::utils::to_hex_string( int(o_ele_ptr[ibytes])) << " ";
                      }
                      std::cout << std::endl;
                    }
                }
            }

            delete [] n_data;
            delete [] o_data;
        }
    }
}
//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_leaf_relaxint_arrays)
{
    const float64 eps = CONDUIT_EPSILON;
    Node info;

    Node i32;
    i32.set(std::vector<int32>{0, 1, 2, 3});

    // same values, different integer types
    Node i64_same;
    i64_same.set(std::vector<int64>{0, 1, 2, 3});
    EXPECT_FALSE(i32.diff(i64_same, info, eps, true));
    EXPECT_FALSE(i64_same.diff(i32, info, eps, true));
    EXPECT_FALSE(i32.diff_compatible(i64_same, info, eps, true));
    EXPECT_FALSE(i64_same.diff_compatible(i32, info, eps, true));
    // without relaxint the types must match
    EXPECT_TRUE(i32.diff(i64_same, info));
    EXPECT_TRUE(i32.diff_compatible(i64_same, info));

    // values differ after the first element
    Node i64_vals;
    i64_vals.set(std::vector<int64>{0, 7, 2, 9});
    EXPECT_TRUE(i32.diff(i64_vals, info, eps, true));
    EXPECT_TRUE(i64_vals.diff(i32, info, eps, true));
    EXPECT_TRUE(i32.diff_compatible(i64_vals, info, eps, true));
    EXPECT_TRUE(i64_vals.diff_compatible(i32, info, eps, true));

    // different lengths
    Node i64_short;
    i64_short.set(std::vector<int64>{0, 1, 2});
    EXPECT_TRUE(i32.diff(i64_short, info, eps, true));
    EXPECT_TRUE(i64_short.diff(i32, info, eps, true));
    // diff_compatible: the shorter array only needs to be a prefix
    EXPECT_TRUE(i32.diff_compatible(i64_short, info, eps, true));
    EXPECT_FALSE(i64_short.diff_compatible(i32, info, eps, true));

    // unsigned vs unsigned
    Node u8, u64_same, u64_diff;
    u8.set(std::vector<uint8>{1, 2, 255});
    u64_same.set(std::vector<uint64>{1, 2, 255});
    u64_diff.set(std::vector<uint64>{1, 2, 256});
    EXPECT_FALSE(u8.diff(u64_same, info, eps, true));
    EXPECT_TRUE(u8.diff(u64_diff, info, eps, true));

    // signed vs unsigned
    Node s16, u32;
    s16.set(std::vector<int16>{1, 2, 3});
    u32.set(std::vector<uint32>{1, 2, 3});
    EXPECT_FALSE(s16.diff(u32, info, eps, true));
    EXPECT_FALSE(u32.diff(s16, info, eps, true));

    Node s16_neg, u32_max;
    s16_neg.set(std::vector<int16>{1, 2, -1});
    u32_max.set(std::vector<uint32>{1, 2, 0xFFFFFFFF});
    EXPECT_TRUE(s16_neg.diff(u32_max, info, eps, true));
    EXPECT_TRUE(u32_max.diff(s16_neg, info, eps, true));

    // relaxint does not relax integer vs floating point
    Node f64;
    f64.set(std::vector<float64>{1.0, 2.0, 3.0});
    EXPECT_TRUE(s16.diff(f64, info, eps, true));

    // inside a tree
    Node a, b, c;
    a["conn"].set(std::vector<int32>{0, 1, 2, 3});
    b["conn"].set(std::vector<int64>{0, 1, 2, 4});
    c["conn"].set(std::vector<int64>{0, 1, 2, 3});
    EXPECT_TRUE(a.diff(b, info, eps, true));
    EXPECT_FALSE(a.diff(c, info, eps, true));
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_leaf_relaxint_scalars)
{
    const float64 eps = CONDUIT_EPSILON;
    Node info;

    // signed vs signed, different widths
    Node i8, i64_same, i64_diff;
    i8.set((int8)-5);
    i64_same.set((int64)-5);
    i64_diff.set((int64)-6);
    EXPECT_FALSE(i8.diff(i64_same, info, eps, true));
    EXPECT_FALSE(i64_same.diff(i8, info, eps, true));
    EXPECT_FALSE(i8.diff_compatible(i64_same, info, eps, true));
    EXPECT_FALSE(i64_same.diff_compatible(i8, info, eps, true));
    EXPECT_TRUE(i8.diff(i64_diff, info, eps, true));
    EXPECT_TRUE(i64_diff.diff(i8, info, eps, true));
    EXPECT_TRUE(i8.diff_compatible(i64_diff, info, eps, true));
    EXPECT_TRUE(i64_diff.diff_compatible(i8, info, eps, true));
    // without relaxint the types must match
    EXPECT_TRUE(i8.diff(i64_same, info));
    EXPECT_TRUE(i8.diff(i64_same, info, eps, false));
    EXPECT_TRUE(i8.diff_compatible(i64_same, info));
    EXPECT_TRUE(i8.diff_compatible(i64_same, info, eps, false));

    // unsigned vs unsigned, different widths
    Node u16, u64_same, u64_diff;
    u16.set((uint16)65535);
    u64_same.set((uint64)65535);
    u64_diff.set((uint64)65536);
    EXPECT_FALSE(u16.diff(u64_same, info, eps, true));
    EXPECT_FALSE(u64_same.diff(u16, info, eps, true));
    EXPECT_TRUE(u16.diff(u64_diff, info, eps, true));
    EXPECT_TRUE(u64_diff.diff(u16, info, eps, true));
    EXPECT_TRUE(u16.diff(u64_same, info));

    // signed vs unsigned
    Node i32, u32_same, u32_diff;
    i32.set((int32)42);
    u32_same.set((uint32)42);
    u32_diff.set((uint32)43);
    EXPECT_FALSE(i32.diff(u32_same, info, eps, true));
    EXPECT_FALSE(u32_same.diff(i32, info, eps, true));
    EXPECT_FALSE(i32.diff_compatible(u32_same, info, eps, true));
    EXPECT_FALSE(u32_same.diff_compatible(i32, info, eps, true));
    EXPECT_TRUE(i32.diff(u32_diff, info, eps, true));
    EXPECT_TRUE(u32_diff.diff(i32, info, eps, true));
    EXPECT_TRUE(i32.diff(u32_same, info));

    // negative signed values never equal unsigned values,
    // even when their bit patterns match
    Node i8_neg, u8_max, i64_neg, u64_max;
    i8_neg.set((int8)-1);
    u8_max.set((uint8)255);
    i64_neg.set((int64)-1);
    u64_max.set((uint64)0xFFFFFFFFFFFFFFFFULL);
    EXPECT_TRUE(i8_neg.diff(u8_max, info, eps, true));
    EXPECT_TRUE(u8_max.diff(i8_neg, info, eps, true));
    EXPECT_TRUE(i64_neg.diff(u64_max, info, eps, true));
    EXPECT_TRUE(u64_max.diff(i64_neg, info, eps, true));
    EXPECT_TRUE(i64_neg.diff_compatible(u64_max, info, eps, true));
    EXPECT_TRUE(u64_max.diff_compatible(i64_neg, info, eps, true));

    // unsigned values above the int64 range
    Node u64_big, i64_min;
    u64_big.set((uint64)0x8000000000000000ULL);
    i64_min.set((int64)(-9223372036854775807LL - 1));
    EXPECT_TRUE(u64_big.diff(i64_min, info, eps, true));
    EXPECT_TRUE(i64_min.diff(u64_big, info, eps, true));

    // scalar vs array
    Node i64_arr;
    i64_arr.set(std::vector<int64>{-5, 7});
    EXPECT_TRUE(i8.diff(i64_arr, info, eps, true));
    EXPECT_TRUE(i64_arr.diff(i8, info, eps, true));
    // diff_compatible: the scalar only needs to match the first element
    EXPECT_FALSE(i8.diff_compatible(i64_arr, info, eps, true));
    EXPECT_TRUE(i64_arr.diff_compatible(i8, info, eps, true));
    EXPECT_TRUE(i8.diff_compatible(u64_max, info, eps, true));

    // relaxint does not relax integer vs floating point
    Node f64;
    f64.set((float64)42.0);
    EXPECT_TRUE(i32.diff(f64, info, eps, true));
    EXPECT_TRUE(f64.diff(i32, info, eps, true));

    // inside a tree
    Node a, b, c;
    a["count"].set((int32)10);
    b["count"].set((uint64)11);
    c["count"].set((uint64)10);
    EXPECT_TRUE(a.diff(b, info, eps, true));
    EXPECT_FALSE(a.diff(c, info, eps, true));
    EXPECT_TRUE(a.diff(c, info));
}

#if 0
//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_leaf_string)
{
    const std::string compare_strs[4] = {"I", "me", "You", "tHeM"};
    char compare_buffs[5][10];

    for(index_t fi = 0; fi < 2; fi++)
    {
        NodeDiffFun diff_nodes = NODE_DIFF_FUNS[fi];

        for(index_t ci = 0; ci < 4; ci++)
        {
            index_t leaf_tid = DataType::CHAR8_STR_ID;
            std::string leaf_str = compare_strs[ci];
            // NOTE(JRC): This test applies a buffer offset to the data being
            // tested to push the data to the end of the buffer. For an
            // example test phrase "me", this buffer looks like the following:
            //         leaf_buff
            //   [ _ _ _ _ _ _ _ m e / ]
            //     0 1 2 3 4 5 6 7 8 9
            DataType leaf_type(leaf_tid, //id
                               leaf_str.length() + 1, // size
                               (10 - leaf_str.length() - 1) * DataType::default_bytes(leaf_tid), // offset
                               DataType::default_bytes(leaf_tid),
                               DataType::default_bytes(leaf_tid),
                               Endianness::DEFAULT_ID);

            // full buffer ?
            char* leaf_buff = (char*)&compare_buffs[ci];
            char* leaf_cstr = (char*)&compare_buffs[ci+1] - leaf_str.length() - 1;

            size_t leaf_buff_size = (size_t)leaf_type.spanned_bytes();
            memset(leaf_buff, 0, leaf_buff_size);
            snprintf(leaf_cstr, leaf_buff_size, "%s", leaf_str.c_str());

            Node n(leaf_type, (void*)leaf_buff, true);
            n.print();

            { // String Similarity Test //
                Node  o(leaf_type, (void*)leaf_buff, true), info;
                o.print();
                EXPECT_FALSE(diff_nodes(n, o, info));
                info.print();
            }

            { // String Difference Test //
                char* diff_buff = (char*)&compare_buffs[4];
                memcpy(diff_buff, leaf_buff, (size_t)leaf_type.spanned_bytes());
                diff_buff[8] += 1;

                Node  o(leaf_type, (void*)diff_buff, true), info;
                n.print();
                std::cout << "vs" << std::endl;
                o.print();
                EXPECT_TRUE(diff_nodes(n, o, info));
                info.print();
            }
        }
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_leaf_mismatch)
{
    const DataType::TypeID leaf_tids[6] = {
        DataType::INT32_ID, DataType::INT64_ID,
        DataType::UINT32_ID, DataType::UINT64_ID,
        DataType::FLOAT32_ID, DataType::FLOAT64_ID
    };

    for(index_t fi = 0; fi < 2; fi++)
    {
        NodeDiffFun diff_nodes = NODE_DIFF_FUNS[fi];

        for(index_t ti = 0; ti < 6; ti++)
        {
            const DataType::TypeID curr_tid = leaf_tids[(ti+0)%6];
            const DataType::TypeID next_tid = leaf_tids[(ti+1)%6];

            DataType curr_type(curr_tid, 1);
            DataType next_type(next_tid, 1);

            const index_t max_bytes = std::max(
                curr_type.bytes_compact(), next_type.bytes_compact());
            int8* max_data = new int8[(size_t)max_bytes];
            memset(max_data, 0, (size_t)max_bytes);

            Node n(curr_type, (void*)max_data, true);
            Node o(next_type, (void*)max_data, true);
            Node info;

            EXPECT_TRUE(diff_nodes(n, o, info));
            EXPECT_TRUE(diff_nodes(o, n, info));

            delete [] max_data;
        }
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_object_item_diff)
{
    const index_t n_num_children = 5;

    Node n_ref, o_ref;
    for(index_t ci = 0; ci < n_num_children; ci++)
    {
        std::string cs = to_string(ci);
        n_ref[cs].set(ci);
        o_ref[cs].set(ci+(ci%2));
    }

    for(index_t fi = 0; fi < 2; fi++)
    {
        NodeDiffFun diff_nodes = NODE_DIFF_FUNS[fi];

        const Node n(n_ref), o(o_ref);
        Node info;
        EXPECT_TRUE(diff_nodes(n, o, info));

        Node &info_children = info["children/diff"];
        for(index_t ci = 0; ci < n_num_children; ci++)
        {
            std::string cs = to_string(ci);
            EXPECT_TRUE(info_children.has_child(cs));
            EXPECT_EQ(
                info_children.fetch(cs).fetch("valid").as_string(),
                (ci % 2 == 0) ? "true" : "false");
        }
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_object_size_diff)
{
    const index_t n_num_children = 5;

    Node n_ref;
    for(index_t ci = 0; ci < n_num_children; ci++)
    {
        n_ref[to_string(ci)].set(ci);
    }

    for(index_t fi = 0; fi < 2; fi++)
    {
        NodeDiffFun diff_nodes = NODE_DIFF_FUNS[fi];

        { // Full vs. Empty Node Test //
            Node n(n_ref), o(DataType::object()), info;
            EXPECT_TRUE(diff_nodes(n, o, info));

            EXPECT_EQ(info["valid"].as_string(), "false");
            EXPECT_TRUE(info["children"].has_child("extra"));
            EXPECT_FALSE(info["children"].has_child("missing"));
            EXPECT_FALSE(info["children"].has_child("diff"));

            Node &info_extra = info["children/extra"];
            EXPECT_EQ(info_extra.number_of_children(), n_num_children);
        }

        { // Equal Node Test //
            Node n(n_ref), o(n_ref), info;
            EXPECT_FALSE(diff_nodes(n, o, info));

            EXPECT_EQ(info["valid"].as_string(), "true");
            EXPECT_TRUE(info["children"].has_child("diff"));
            EXPECT_FALSE(info["children"].has_child("extra"));
            EXPECT_FALSE(info["children"].has_child("missing"));

            Node &info_diff = info["children/diff"];
            EXPECT_EQ(info_diff.number_of_children(), n_num_children);

            for(index_t ci = 0; ci < n_num_children; ci++)
            {
                std::string cs = to_string(ci);
                EXPECT_TRUE(info_diff.has_child(cs));
            }
        }

        { // Half-Full Node Check //
            Node n(n_ref), o(n_ref), info;
            for(index_t ci = 0; ci < n_num_children; ci++)
            {
                if(ci % 2 == 1)
                {
                    o.remove(to_string(ci));
                }
            }

            EXPECT_TRUE(diff_nodes(n, o, info));

            EXPECT_EQ(info["valid"].as_string(), "false");
            EXPECT_TRUE(info["children"].has_child("diff"));
            EXPECT_TRUE(info["children"].has_child("extra"));
            EXPECT_FALSE(info["children"].has_child("missing"));

            Node &info_extra = info["children/extra"];
            EXPECT_EQ(info_extra.number_of_children(), n_num_children/2);

            Node &info_diff = info["children/diff"];
            for(index_t ci = 0; ci < n_num_children; ci++)
            {
                if(ci % 2 != 1)
                {
                    EXPECT_TRUE(info_diff.has_child(to_string(ci)));
                }
            }
        }
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_list_item_diff)
{
    const index_t n_num_children = 5;

    Node n_ref, o_ref, info;
    for(index_t ci = 0; ci < n_num_children; ci++)
    {
        n_ref.append().set(ci);
        o_ref.append().set(ci+(ci%2));
    }

    for(index_t fi = 0; fi < 2; fi++)
    {
        NodeDiffFun diff_nodes = NODE_DIFF_FUNS[fi];

        const Node n(n_ref), o(o_ref);
        Node info;
        EXPECT_TRUE(diff_nodes(n, o, info));

        Node &info_children = info["children/diff"];
        for(index_t ci = 0; ci < n_num_children; ci++)
        {
            EXPECT_EQ(
                info_children.child(ci).fetch("valid").as_string(),
                (ci % 2 == 0) ? "true" : "false");
        }
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compare, compare_list_size_diff)
{
    const index_t n_num_children = 5;

    Node n_ref;
    for(index_t ci = 0; ci < n_num_children; ci++)
    {
        n_ref.append().set(ci);
    }

    for(index_t fi = 0; fi < 2; fi++)
    {
        NodeDiffFun diff_nodes = NODE_DIFF_FUNS[fi];

        { // Full vs. Empty Node Check //
            Node n(n_ref), o(DataType::list()), info;
            EXPECT_TRUE(diff_nodes(n, o, info));

            EXPECT_EQ(info["valid"].as_string(), "false");
            EXPECT_TRUE(info["children"].has_child("extra"));
            EXPECT_FALSE(info["children"].has_child("missing"));
            EXPECT_FALSE(info["children"].has_child("diff"));

            Node &info_extra = info["children/extra"];
            EXPECT_EQ(info_extra.number_of_children(), n_num_children);
        }

        { // Equal Node Check //
            Node n(n_ref), o(n_ref), info;
            EXPECT_FALSE(diff_nodes(n, o, info));

            EXPECT_EQ(info["valid"].as_string(), "true");
            EXPECT_TRUE(info["children"].has_child("diff"));
            EXPECT_FALSE(info["children"].has_child("extra"));
            EXPECT_FALSE(info["children"].has_child("missing"));

            Node &info_diff = info["children/diff"];
            EXPECT_EQ(info_diff.number_of_children(), n_num_children);
        }

        { // Half-Full Node Check //
            Node n(n_ref), o(n_ref), info;
            for(index_t ci = n_num_children - 1; ci >= n_num_children / 2; ci--)
            {
                o.remove(ci);
            }

            EXPECT_TRUE(diff_nodes(n, o, info));

            EXPECT_EQ(info["valid"].as_string(), "false");
            EXPECT_TRUE(info["children"].has_child("diff"));
            EXPECT_TRUE(info["children"].has_child("extra"));
            EXPECT_FALSE(info["children"].has_child("missing"));

            Node &info_extra = info["children/extra"];
            EXPECT_EQ(info_extra.number_of_children(), n_num_children/2+1);

            Node &info_diff = info["children/diff"];
            EXPECT_EQ(info_diff.number_of_children(), n_num_children/2);
        }
    }
}


//-----------------------------------------------------------------------------
TEST(conduit_node_compare, check_string_diffs)
{
    Node n_a, n_b, info;
    
    n_a.set("a is first");
    n_b.set("b is second");

    n_a.diff(n_b,info);
    info.print();
    EXPECT_EQ(info["errors"][0].as_string(),
              "data_array::diff: data string mismatch (\"a is first\" vs \"b is second\")");

    n_a.diff_compatible(n_b,info);
    info.print();
    EXPECT_EQ(info["errors"][0].as_string(),
              "data_array::diff_compatible: data string mismatch (\"a is first\" vs \"b is second\")");

    // now make both node a and node b the same
    n_b.set("a is first");
    n_a.print();
    n_b.print();
    // no diff
    EXPECT_FALSE(n_a.diff(n_b,info));
    info.print();

    n_a.reset();
    n_b.reset();

    // init to empty dtype of char8
    n_a.set(DataType::char8_str(0));
    n_b.set(DataType::char8_str(0));
    // no diff.
    EXPECT_FALSE(n_a.diff(n_b,info));

    n_a.reset();
    n_b.reset();

    n_a.set(DataType::char8_str(0));
    n_b.set("here");
    // diff
    EXPECT_TRUE(n_a.diff(n_b,info));
    info.print();

    n_a.reset();
    n_b.reset();

    n_a.set("here");
    n_b.set(DataType::char8_str(0));
    // diff
    EXPECT_TRUE(n_a.diff(n_b,info));
    info.print();

    n_a.reset();
    n_b.reset();

    // following cases work w/o reset
    // b/c set will include null term

    n_a.set("");
    n_b.set("");
    // no diff.
    EXPECT_FALSE(n_a.diff(n_b,info));

    n_a.set("");
    n_b.set("here");

    EXPECT_TRUE(n_a.diff(n_b,info));
    info.print();

    n_a.set("here");
    n_b.set("");

    EXPECT_TRUE(n_a.diff(n_b,info));
    info.print();

    //------
    // check diff_compatible
    //------

    // no diff compat
    n_a.set("he");
    n_b.set("here");
    EXPECT_FALSE(n_a.diff_compatible(n_b,info));

    // not sym, yes diff
    EXPECT_TRUE(n_b.diff_compatible(n_a,info));
    info.print();

    // no diff compat
    n_a.set("her");
    n_b.set("here");
    EXPECT_FALSE(n_a.diff_compatible(n_b,info));

    // YES diff compat
    n_a.set("hx");
    n_b.set("here");
    EXPECT_TRUE(n_a.diff_compatible(n_b,info));
    info.print();

}

#endif
