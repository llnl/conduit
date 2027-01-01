// Copyright (c) Lawrence Livermore National Security, LLC and other Conduit
// Project developers. See top-level LICENSE AND COPYRIGHT files for dates and
// other details. No copyright assignment is required to contribute to Conduit.

//-----------------------------------------------------------------------------
///
/// file: conduit_node_compact.cpp
///
//-----------------------------------------------------------------------------

#include "conduit.hpp"

#include <cstring>
#include <iostream>
#include <limits>
#include "gtest/gtest.h"

using namespace conduit;

//-----------------------------------------------------------------------------
TEST(conduit_node_compact, compact_1)
{

    uint32   vals[] = {10,20,30,40,50,60,70,80,90,100};

    
    Generator g("{vals: {dtype:uint32, length:5, stride:8}}",
                "conduit_json",
                vals);
    Node n(g,true);

    EXPECT_EQ(36,n.total_strided_bytes());
    EXPECT_EQ(20,n.total_bytes_compact());
    n.print();
    Node nc;
    n.compact_to(nc);
    nc.schema().print();
    nc.print_detailed();
    EXPECT_EQ(20,nc.total_strided_bytes());
    EXPECT_EQ(20,nc.total_bytes_compact());

    uint32_array n_arr  = n["vals"].as_uint32_array();
    uint32_array nc_arr = nc["vals"].as_uint32_array();
    EXPECT_EQ(n_arr[2],nc_arr[2]);
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compact, compact_2)
{

    float64 vals[] = { 100.0,-100.0,200.0,-200.0,300.0,-300.0,400.0,-400.0,500.0,-500.0};
    Generator g1("{dtype: float64, length: 5, stride: 16}",
                 "conduit_json",
                 vals);
    
    Generator g2("{dtype: float64, length: 5, stride: 16, offset:8}",
                 "conduit_json",
                  vals);

    Node n1(g1,true);
    n1.print();

    Node n2(g2,true);
    n2.print();
    
    Node ninfo;
    n1.info(ninfo);
    ninfo.print();

    Node n1c;
    n1.compact_to(n1c);

    n1c.schema().print();
    n1c.print_detailed();
    n1c.info(ninfo);
    ninfo.print();

    float64_array n1_arr  = n1.as_float64_array();
    float64_array n1c_arr = n1c.as_float64_array();
    for(index_t i=0;i<5;i++)
    {
        EXPECT_EQ(n1_arr[i],n1c_arr[i]);
    }    
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compact, compact_3)
{

    float64 vals[] = { 100.0,-100.0,200.0,-200.0,300.0,-300.0,400.0,-400.0,500.0,-500.0};

    Node n;
    n["a"].set_external(vals,10);
    n.print();

    Node nc;
    n.compact_to(nc);
    nc.schema().print();
    nc.print_detailed();
    nc.info().print();

    float64_array n_arr  = n["a"].as_float64_array();
    float64_array nc_arr = nc["a"].as_float64_array();
    for(index_t i=0;i<10;i++)
    {
        EXPECT_EQ(n_arr[i],nc_arr[i]);
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compact, aligned_offsets)
{
    uint16 ids[] = {17,100,19,101};
    Node n;
    n["topology"] = "mesh";
    n["empty"].set(DataType::float64(0));
    n["ids"].set_external(ids,2,0,4);
    n["list"].append() = float32(4.5);
    n["list"].append() = uint8(12);
    n["tail"] = float64(3.25);

    Node packed, unaligned, aligned;
    n.compact_to(packed);
    n.compact_to(unaligned,false);
    EXPECT_EQ(22,packed.allocated_bytes());
    EXPECT_EQ(5,packed["ids"].dtype().offset());
    EXPECT_EQ(9,packed["list"][0].dtype().offset());
    EXPECT_EQ(13,packed["list"][1].dtype().offset());
    EXPECT_EQ(14,packed["tail"].dtype().offset());
    EXPECT_TRUE(packed.schema().equals(unaligned.schema()));

    size_t padding = 0;
    utils::set_memset_handler([&padding](void *ptr, int value, size_t num)
    {
        padding += num;
        std::memset(ptr,value,num);
    });
    n.compact_to(aligned,true);
    utils::set_memset_handler(utils::default_memset_handler);

    EXPECT_EQ(22,aligned.total_bytes_compact());
    ASSERT_EQ(32,aligned.allocated_bytes());
    EXPECT_FALSE(aligned.is_contiguous());
    EXPECT_EQ(6,aligned["ids"].dtype().offset());
    EXPECT_EQ(12,aligned["list"][0].dtype().offset());
    EXPECT_EQ(16,aligned["list"][1].dtype().offset());
    EXPECT_EQ(24,aligned["tail"].dtype().offset());
    EXPECT_EQ(17,aligned["ids"].as_uint16_array()[0]);
    EXPECT_EQ(19,aligned["ids"].as_uint16_array()[1]);
    EXPECT_EQ(4.5,aligned["list"][0].as_float32());
    EXPECT_EQ(12,aligned["list"][1].as_uint8());
    EXPECT_EQ(3.25,aligned["tail"].as_float64());

    EXPECT_EQ(10,padding);
    const uint8 *data = static_cast<const uint8 *>(aligned.data_ptr());
    for(index_t i : {5,10,11,17,18,19,20,21,22,23})
    {
        EXPECT_EQ(0,data[i]);
    }
}

//-----------------------------------------------------------------------------
TEST(conduit_node_compact, aligned_size_error)
{
    uint8 value = 0;
    Node n, dest;
    n["bytes"].set_external(&value,std::numeric_limits<index_t>::max());
    n["time"] = float64(1.0);

    dest["old"] = 1;
    EXPECT_THROW(n.compact_to(dest,true),conduit::Error);
    ASSERT_TRUE(dest.dtype().is_empty());
    EXPECT_EQ(0,dest.number_of_children());

    dest["old"] = 2;
    auto handler = utils::error_handler();
    utils::set_error_handler([](const std::string &, const std::string &, int) {});
    n.compact_to(dest,true);
    utils::set_error_handler(handler);
    ASSERT_TRUE(dest.dtype().is_empty());
    EXPECT_EQ(0,dest.number_of_children());
    dest["new"] = 3;
    EXPECT_EQ(3,dest["new"].as_int());
}
