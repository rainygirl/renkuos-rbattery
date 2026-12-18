NAME     = rbattery
CXX     ?= g++
CXXFLAGS = -Wall -O2
LIBS     = -lbe

$(NAME): rbattery.cpp battery_logic.h health_history.h rbattery_strings.h rbattery.rdef
	$(CXX) $(CXXFLAGS) -o $(NAME) rbattery.cpp $(LIBS)
	rc -o $(NAME).rsrc rbattery.rdef
	xres -o $(NAME) $(NAME).rsrc
	mimeset -f $(NAME)

BIN = $(HOME)/config/non-packaged/bin

# Add the tray item now (also what you run once to "install" it).
install: $(NAME)
	./$(NAME)

# Remove it from the tray.
uninstall: $(NAME)
	./$(NAME) --remove

# Deploy to a permanent location and (re)add to the tray. IMPORTANT: Deskbar
# memory-maps the executable while the replicant is loaded, so overwriting it
# in place corrupts the running copy and crashes Deskbar. Always remove it
# first (unloading the add-on), then copy, then add.
deploy: $(NAME)
	-test -x $(BIN)/$(NAME) && $(BIN)/$(NAME) --remove || true
	mkdir -p $(BIN)
	cp $(NAME) $(BIN)/$(NAME)
	$(BIN)/$(NAME)

# Host tests of the estimator, the notification rules and the translations;
# any C++ compiler, no Haiku needed.
HOSTCXX ?= c++
test: tests/test_logic.cpp battery_logic.h health_history.h rbattery_strings.h
	$(HOSTCXX) -Wall -Wextra -O2 -o tests/test_logic tests/test_logic.cpp
	./tests/test_logic

clean:
	rm -f $(NAME) $(NAME).rsrc tests/test_logic

.PHONY: install uninstall deploy clean test
