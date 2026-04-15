

//#include <iostream>
//#include <vector>
//#include <string>
#include "ndimainwindow.h"

#include <QApplication>

//using namespace std;

int main(int argc, char *argv[])
{
    // Test console application
    /*
    vector<string> msg {"Hello", "C++", "World", "building", "C++ code", "using CMake"};
    for (const string& word : msg)
    {
        cout << word << " ";
    }
    cout << endl;
    // End of test console
    */

    QApplication a(argc, argv);

    NDIMainWindow w;
    w.show();
    return a.exec();
}
