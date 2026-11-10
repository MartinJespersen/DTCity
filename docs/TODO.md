# Final project fixes TODO:
- Implement changes from last commit on main branch 
- Linux and Windows tests
  - Install dir is created
  - Integrated and device gpu
- Area should depend on the Scenario 
  - However what to do about custom geometry?
- Finish Readme showing how to
  - using python script to build layer
  - compile and run simulator and city client
- Finish documentation of software
  - Investigate how well LLM does this. (Prasad)
  

# features
- Make debug logging internal to layer.
- Ring buffer should be used and its state (how much it is filled up) should be what is controlling when new data should be fetched 
- Agent pr road visualization
  - heap map?
* chunk_list should not allow chunk items with count larger than capacity
* For Cpp Allocator
  * Should work on arrays and initializer lists as well
  * std::construct_at and std::destroy_at could be used instead of what is done at the moment.
* 3D geometry
  <!--* include LOD2 geometry-->
  * Get 3D geometry from host path
  * Create window to list 5-by-5km geometry with corresponding connection point.
* Make application work on arm arhitecture 
  * Make app work on MACOS

# Future Improvements:
* Improve BufferInfo creation and especially the render interface functions.
* Descriptor set layouts are badly handled at the moment and the how it is allocated, used and destroyed should be improved.
* Layers should compile as separate units
* Error handling improvements - error handling should not be ExitWithError everywhere
* Consider testing and how to do it
* Improve the HTTP library implementation
  * Probably consider using a cross platform library only instead of a mix
* Threads in asset store should manage have more than one available command buffer in the thread command pool.
* Linux support:
  * HTTP client implementation improvements on linux (move away from httplib)
* Make executable stand alone:
  * What to do about shaders
    * compiled directly into executable?
  * What to do about assets and textures that are not part of executable
* Add performance tests in developer workflow and in Github Actions
* Asset management changes
  * Use a list of fences for draw and compute calls that waits for asynchrounously loaded assets
