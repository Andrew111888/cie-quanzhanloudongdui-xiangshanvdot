include VSimTop.mk

$(VDOT4_OUT)/probe.o: $(VDOT4_PROBE)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -I. -O2 -c $< -o $@

$(VDOT4_OUT)/emu: $(VDOT4_OUT)/probe.o $(VK_USER_OBJS) $(VK_GLOBAL_OBJS) $(VM_PREFIX)__ALL.a $(VM_HIER_LIBS)
	$(LINK) $(LDFLAGS) -Wl,--wrap=_ZN7VSimTop9eval_stepEv $^ $(LOADLIBES) $(LDLIBS) $(LIBS) $(SC_LIBS) -o $@
