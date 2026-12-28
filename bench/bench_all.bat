echo == TEST ALLOCATORS == >> bench_out.log
"D:\projects\C++\pmalloc\cpp\bench\srcs\bench_clang_crt.exe" >> bench_out.log
"D:\projects\C++\pmalloc\cpp\bench\srcs\bench_clang_mi.exe" >> bench_out.log
"D:\projects\C++\pmalloc\cpp\bench\srcs\bench_clang_pm.exe" >> bench_out.log
"D:\projects\C++\pmalloc\cpp\bench\srcs\bench_clang_tc.exe">> bench_out.log
echo == TEST PMALLOC + PMALLOC::x3D == >> bench_out.log
"D:\projects\C++\pmalloc\cpp\bench\srcs\bench2.exe" >> bench_out.log
echo == TEST SPEED SAFE API  == >> bench_out.log
"D:\projects\C++\pmalloc\cpp\bench\srcs\strfast\bench_str.exe" >> bench_out.log
echo == TEST  SAFE API  == >> bench_out.log
"D:\projects\C++\pmalloc\cpp\bench\ptype_ex.exe" >> bench_out.log
echo 0| "D:\projects\C++\pmalloc\cpp\bench\pptr_test.exe">> bench_out.log
echo uaf_vec| "D:\projects\C++\pmalloc\cpp\bench\ptype.exe">> bench_out.log
echo uaf_pptr| "D:\projects\C++\pmalloc\cpp\bench\ptype.exe">> bench_out.log
echo oob_vec| "D:\projects\C++\pmalloc\cpp\bench\ptype.exe">> bench_out.log
echo oob_arr| "D:\projects\C++\pmalloc\cpp\bench\ptype.exe">> bench_out.log
echo oob_neg| "D:\projects\C++\pmalloc\cpp\bench\ptype.exe">> bench_out.log
echo i32_over| "D:\projects\C++\pmalloc\cpp\bench\ptype.exe">> bench_out.log
"D:\projects\C++\pmalloc\cpp\bench\ptype.exe">> bench_out.log
