include VSimTop.mk

$(VDOT_TRACE_OUT)/probe.o: $(VDOT_TRACE_CPP)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -I. -O2 -c $< -o $@

$(VDOT_TRACE_OUT)/emu: $(VDOT_TRACE_OUT)/probe.o $(VK_USER_OBJS) $(VK_GLOBAL_OBJS) $(VM_PREFIX)__ALL.a $(VM_HIER_LIBS)
	$(LINK) $(LDFLAGS) -Wl,--wrap=_ZN7VSimTop9eval_stepEv -Wl,--wrap=v_difftest_InstrCommit \
	  $^ $(LOADLIBES) $(LDLIBS) $(LIBS) $(SC_LIBS) -o $@
